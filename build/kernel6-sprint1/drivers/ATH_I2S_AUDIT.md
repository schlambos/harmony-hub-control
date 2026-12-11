# `harmony_i2s.c` vs stock `ath_i2s.ko`: register-by-register audit

Offline audit, 2026-12-11. No hub contact.

Sources:

- stock module: `re/ghidra/c/ath_i2s_ko.c` (coverage-fixed decompile of
  `re/rootfs-pristine/lib/modules/2.6.31-g89d565c/ath_i2s.ko`)
- stock userland: `re/reports/ir.md` and `re/tools/work-ir/v2/hal.c`
  (`hornet_i2s_open` 0x407274, `hornet_i2s_clock` 0x407440, `hornet_i2s_read` 0x407858,
  `hornet_i2s_write` 0x407728, `hornet_i2s_write_start` 0x4079dc,
  `hornet_i2s_write_complete` 0x40797c, `ir_loopback_thread` 0x42342c, `ir_read_thread` 0x423994)
- this driver: `build/kernel6-sprint1/drivers/harmony_i2s.c`

Register bases as the stock module uses them: MBOX `0xb80a0000`, stereo `0xb80b0000`,
GPIO `0xb8040000`.

## 1. What the stock userland actually does

Two file descriptors, held open for the life of the process:

| fd | opened by | flags | used for |
|---|---|---|---|
| transmit | `ir_send_thread` 0x422264, once at thread start | `hornet_i2s_open(1)` = **O_WRONLY** | `write`, `I2S_START`, `I2S_DRAIN`, `I2S_FREQ` |
| receive | `ir_read_thread` 0x423994 / `ir_loopback_thread` 0x42342c, per capture | `hornet_i2s_open(0)` = **O_RDONLY** | `read`, `I2S_FREQ` |

`hornet_i2s_open` then issues, on whichever fd it just opened:
`I2S_DSIZE 16` → `I2S_MODE 2` → `I2S_VOLUME 15`.

Receive side (`ir.cap`): open → DSIZE/MODE/VOLUME → `I2S_FREQ` at 1500 ns (`0x258000`) →
`read(fd, buf, 192)` in a loop. The first read returns 0 and only starts the RX DMA; every
later read returns one 768-byte buffer. hal loops `while (uVar6 < param_3)`, so a 0 return
just makes it call `read()` again.

Loopback self-test (`ir.loopback`): sleep 1 s → start `ir_loopback_thread` → that thread
opens O_RDONLY, does **not** set the clock (ops+0x24 is NULL), and starts reading →
`ir_send(pkt@0x463458, 22, 0, 0, ports=7)`. The send thread then calls
`hornet_i2s_clock(fd_tx, 1334)`, i.e. `I2S_FREQ 0x215999`.

**That ordering is the key to the two reported symptoms.** See §4.

## 2. Register and state comparison

| area | stock `ath_i2s.ko` | `harmony_i2s.c` | verdict |
|---|---|---|---|
| `init_module` GPIO | `GPIO_FUNCTION_1 (0xb8040028) \|= 0x24000000` | `writel(readl(gpio_func1) \| 0x24000000, gpio_func1)`, DTS `reg = <… 0x18040028 0x4>` | identical |
| `init_module` pin dir | `0xb8040000 \|= 0x10012000` (GPIO 28/16/13 out) | `devm_gpiod_get_array("ir", GPIOD_OUT_LOW)`, DTS `ir-gpios = <16>,<28>,<13>` ACTIVE_LOW | equivalent; order matches stock's bit0→16, bit1→28, bit2→13 |
| `init_module` reset | `ar7240_reset(1)` | `reset_control_assert/deassert` on `resets = <&rst 0>` | equivalent (IR send works) |
| `init_module` clock/config | `CLK_DIV = 0x215999`, `CONFIG = 0xa21302`, `i2s_reset()` | same three, in the same order | identical |
| `i2s_reset` | `MBOX_FIFO_RESET = 0xff`; udelay 500; `CONFIG \|= 0x80000`; udelay 100 | `stereo_reset()`: same four steps | identical |
| `open` | 512 TX / 128 RX descriptors, 768-byte buffers, 12-byte descriptors; `-EBUSY` on a second opener of the same side; `i2s_reset()` + `MBOX_DMA_POLICY = 0x62` only when **both** sides were closed | `ring_alloc` 512/128, 768, 12; `first = !rx.open && !tx.open` guards both | identical, **except** the O_RDWR rule (fixed, §3) |
| descriptor init | `size = 0x300`, `length = 0x300` (bits 12-23), `buf`/`next` masked to 28 bits, OWN set for RX only | `BUF_SIZE \| (BUF_SIZE << 12) \| (rx ? DESC_OWN : 0)`, full 32-bit `buf`/`next` | identical (physical addresses are < 2^28 here) |
| `I2S_VOLUME` | `STEREO_VOLUME = v << 8 \| v` | `writel(v \| (v << 8), …)` | identical |
| `I2S_FREQ` | if unchanged return; pause a **running** TX / RX; write `CLK_DIV`; `i2s_reset()`; resume what it paused | same, but on `started` rather than "running", and TX is only resumed when the ring is not idle | see §3 and §5 |
| `I2S_DSIZE` | `CONFIG = 0xa00302/0xa21302/0xa22b02/0xa23b02`, `i2s_reset()`; `-ENOTSUPP` otherwise | `dsize_config()` + `stereo_reset()`; `-ENOTSUPP` otherwise | identical |
| `I2S_MODE` | `arg == 2 ? CONFIG & ~0x4000 : CONFIG \| 0x4000` | identical | identical |
| `I2S_START` | port bits 16-18 → GPIO; `loop == 0` → `replay_start = head`; first call programs `MBOX_TX_DESC` + `DMA_START`, later calls `DMA_RESUME` | identical sequence | identical |
| `I2S_DRAIN` | `replay_start = head`; `DMA_RESUME`; wait until the DMA's done index reaches head | `replay = head`; resume (or start, if never started and the ring is not empty); wait for `tx_idle()` | equivalent, and slightly safer: the wait is a full-ring scan, not an index |
| `write` | fills descriptors, records the first descriptor of this write as `replay_start`, blocks while the ring is full | same, with a 5 s per-descriptor bound and an `-E2BIG` guard | equivalent; the bound is a 6.18-only addition |
| `read` | first call: program `MBOX_RX_DESC`, `DMA_START`, return 0. Later: `DMA_RESUME`, wait for `desc[head]` OWN to clear, copy **768** bytes whatever was asked, re-arm with `size = min(asked, 768)` and OWN, advance head | identical | identical |
| `intr` TX | done index advances one per TX interrupt; when it reaches the last written descriptor and `replay_start != head`, re-arm `[replay_start, head)` and restart there | `tx_idle()` scans all 512 descriptors instead of an index; same replay rule | equivalent result, O(512) per interrupt, and the scan races the DMA's own descriptor writes. Not changed: the hold path is proven on hardware. |
| `intr` RX | wake the reader, then `DMA_RESUME` unconditionally | wake, then `DMA_RESUME` while `rx.open` | equivalent |
| `close` | running: clear OWN on **every** descriptor, resume so the engine stops on its own; stopped: wait for every descriptor to come back. Then unmap and free | pause, then free immediately | **defect — fixed, §3** |

## 3. Defects found and fixed

### 3.1 `hi2s_open()` rejected `O_RDWR` (fixed)

Stock `ath_i2s_open` (0x100f0) tests the mode bits separately and lets the **read bit win**:

```c
if ((f_mode & FMODE_READ)  && rx_open)  return -EBUSY;   /* "I2S mic busy"     */
if ((f_mode & FMODE_WRITE) && tx_open)  return -EBUSY;   /* "I2S speaker busy" */
side = (f_mode & FMODE_READ) ? mic : speaker;
```

An `O_RDWR` open with the receive side free therefore takes the **mic** ring and works.
`harmony_i2s.c` returned `-EINVAL` for `O_RDWR` outright. hal only ever uses `O_RDONLY` and
`O_WRONLY`, so nothing on the hub hit it, but anything opening `/dev/i2s` once for both
directions failed on 6.18 and worked on 2.6.31. Now matches stock. Covered by
`tests/harmony_i2s_state_test.c` ("O_RDWR" section).

### 3.2 `hi2s_release()` freed DMA memory the engine could still be writing (fixed)

Stock `ath_i2s_close` (0x107b8) never frees a ring the engine may still be walking: with the
DMA running it clears the owner bit on every descriptor and resumes, so the engine finds
nothing to do and stops on its own; with the DMA stopped it waits for the last descriptor to
come back. Only then does it `dma_unmap_single` / `dma_free_coherent`.

`harmony_i2s.c` wrote `DMA_PAUSE` and went straight to `ring_free()`. `DMA_PAUSE` is not
synchronous: a close during an active transmit or capture could leave the MBOX engine writing
into memory that had already been freed. hal closes `/dev/i2s` at the end of **every**
`ir.cap` and **every** `ir.loopback`, so this is squarely on the learn path.

Now: clear OWN on every descriptor, `wmb()`, `DMA_RESUME` so the engine stops on the empty
ring, then free. Covered by the "close" section of the host test.

### 3.3 Not changed, deliberately

- **The TX done index in `hi2s_irq`.** Stock advances a `done` index once per TX interrupt;
  this driver scans all 512 descriptors (`tx_idle()`) inside the spinlock. The result is the
  same, but the scan is O(512) per interrupt and reads descriptors the DMA may be updating.
  Replacing it touches the one IR path that is proven on hardware (664 hardware replays, 18
  drains, no timeout), so it is left alone and recorded here instead.
- **RX `dma_cache_sync`.** Stock uses `__kmalloc` + `dma_map_single` + `dma_cache_sync` on
  every read. This driver uses `dma_alloc_coherent`, which on MIPS non-coherent DMA returns
  an uncached alias, so no sync is needed. Equivalent on this SoC.
- **`I2S_FREQ` not resuming an idle transmit DMA.** This is the one deliberate behavioural
  difference from stock and is discussed in §5.

## 4. The two reported symptoms, and what the evidence does and does not show

### 4.1 `ir.loopback` 62,468 Hz after module load, 0 Hz after the first IR transmit

The two runs differ in exactly one thing: **whether `I2S_FREQ` actually changes the divider.**

- Right after module load `STEREO_CLK_DIV` is `0x215999`. `ir.loopback` transmits at 62.5 kHz,
  whose `pulse_bclk_ns` is 1334 → `div = 1334/40 = 33.35` → `0x215999`. `I2S_FREQ` sees an
  unchanged register and returns immediately. **No `i2s_reset()` runs under the running RX
  DMA**, and the capture works.
- After any IR send at a different carrier (40 kHz → `0x341999`, 38 kHz → `0x36d333`, …) the
  register no longer matches, so the loopback's `I2S_FREQ` takes the full path:
  pause RX → write divider → `stereo_reset()` → resume RX. **The capture dies.**

That is a complete explanation of *when* it fails. It does **not** establish *why* the reset
path kills a running RX capture, and it cannot be a divergence from stock: stock's `I2S_FREQ`
does the same pause / reset / resume on a running RX DMA, and hal's own self-test passes on
2.6.31. The two candidates that follow from the register writes are:

1. `MBOX_FIFO_RESET = 0xff` resets the RX FIFO while the RX DMA is paused but still holds
   owned descriptors, and `DMA_RESUME` then restarts from a stale internal pointer;
2. `STEREO_CONFIG |= 0x80000` (the stereo block reset) leaves the receive side of the shared
   stereo block needing more than a `DMA_RESUME`.

Both are hardware behaviour. Neither can be decided from the decompile, and the emulator has
no MBOX. **Not fixed.**

### 4.2 `/api/capture` and `i2s_rx_probe` see nothing at 1500 ns, but the probe saw a remote at 1334 ns

The learn path sets the clock **before** the first read, so the RX DMA is not running when
`I2S_FREQ` resets anything. The reset path is therefore **not** the cause here, and §4.1's
mechanism does not apply.

What remains is one of:

1. **The divider value itself.** `0x215999` (1334 ns) is the power-on default and is also the
   TX clock of the loopback packet. `0x258000` (1500 ns) is only ever used for learning.
   Nothing offline can show that the stereo block samples the raw photodetector correctly at
   37.5 in 16.16 and not at 33.35.
2. **Trial variation.** The probe result was one run, aimed at the top of the hub; the README
   records that the sensor saw nothing aimed at the front or back.

**Not fixed.**

### 4.3 What is *not* a driver bug

`ir.md` §3 records that `hornet_i2s_read` loops until it has read exactly the number of bytes
it asked for, while the driver always returns a whole 768-byte buffer. The loopback thread
passes `ops+0x0c` = 768 bytes to the run-length decoder and the learn thread passes
`ops+0x10` = 192. That is hal's own inconsistency; the driver matches stock in returning 768.

## 5. The one deliberate divergence: `I2S_FREQ` and an idle transmit DMA

Stock resumes whichever DMA it paused. `harmony_i2s.c` skips the transmit resume when the TX
ring is idle:

```c
if (s->tx.started && !tx_idle(s))
	writel(DMA_RESUME, s->mbox + MBOX_TX_CTRL);
```

The stated reason (README "Hub 2 validation"): resuming an empty transmit DMA after the reset
left the receiver reading only idle samples, and hal sets the clock before every learn. **That
change has never been tested**, and it is the only place where this driver does something
stock does not on a path that matters for IR learning.

The plausible mechanism is real: the stereo block is a master (CONFIG bit 21) shared by both
directions, and a TX DMA left running on an empty ring keeps the block in transmit mode. But
"resuming TX" and "RX reads idle samples" are two observations from one build; the A/B was
never run. It is pinned by the host test so it cannot change silently:

```
ok - clock change, idle tx: an idle transmit DMA stays stopped across a clock change
```

## 6. Targeted hardware test to hand back (needs Hub 2 and a remote)

Run these in order from a shell on a 6.18 hub, with `/var/volatile/i2s_rx_probe` (built from
`tools/i2s_rx_probe.c`) in RAM. No flashing.

1. **Isolate the reset path from the divider value.** With hal stopped
   (`touch /etc/melodious-off`, or run from recovery), `rmmod harmony_i2s; insmod harmony_i2s.ko`
   so `STEREO_CLK_DIV` is `0x215999` again, then
   `i2s_rx_probe 10 192 0x215999 /var/volatile/a.bin` while pressing a remote 5 cm above the
   top of the hub. `tr -d '\377' < a.bin | wc -c` must be > 0 — this is the known-good
   baseline.
2. **Same clock, forced reset.** Add a kernel-side A/B: `insmod harmony_i2s.ko` then write
   `0x215999` again — it is a no-op — versus writing `0x215998` and then `0x215999`
   (two resets, back to the known-good divider). If step 1 passes and this fails, the reset
   path is the cause (§4.1) and the fix is to restart rather than resume the RX DMA after
   `stereo_reset()`.
3. **The divider value alone.** `i2s_rx_probe 10 192 0x258000 /var/volatile/b.bin` with the
   remote in the same place. If step 1 passes and this fails with no reset in between, the
   1500 ns sampling clock itself is the problem (§4.2).
4. **The A/B for §5.** With the probe open on the RX fd and a send queued on the TX fd,
   toggle the idle-TX resume in `I2S_FREQ` and re-run step 3. This is the one change that has
   never been tested.
5. **Loopback.** `ir.loopback` immediately after a module reload, then again after
   `ir.test {time: 1}` (which leaves the divider at 40 kHz). The first must read ~62,468 Hz
   and the second must not read 0 Hz.

Record `dmesg | grep -i i2s`, `/proc/interrupts | grep i2s`, and
`cat /sys/class/bluetooth/hci0/class` alongside.

## 7. Host test

`tests/harmony_i2s_state_test.c` compiles the driver source itself against
`tests/host_shim.h`, a model of the MBOX DMA that completes one owned descriptor per step and
raises the matching interrupt status bit, with the blocking waits driven by that engine. It
runs hal's real sequences — open/DSIZE/MODE/VOLUME, the first-read-starts-RX read loop, an
`I2S_FREQ` under a running capture, a one-shot send, a held key with hardware replay, an
`I2S_DRAIN`, a clock change with an idle TX ring, and both closes — and asserts the register
and descriptor state after each.

It is a regression guard on the register and state machine. It cannot show whether the AR9330
stereo block delivers samples after a clock change; that needs §6.

```
cc -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
   -I build/kernel6-sprint1/tests/host-shim -I build/kernel6-sprint1/drivers \
   -o /tmp/harmony_i2s_state_test build/kernel6-sprint1/tests/harmony_i2s_state_test.c
/tmp/harmony_i2s_state_test
```
