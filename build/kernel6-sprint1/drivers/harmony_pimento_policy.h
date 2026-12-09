/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Night mode policy for the Hub's front light (issue #279). Plain C with no kernel types, so
 * the driver, the host test (tests/pimento_policy_test.c) and the QEMU test share one table.
 *
 * What the stock userland writes to /sys/class/input/input0/led, and what it means. Decoded
 * from the stock 2.6.31 driver (re/ghidra/c/kernel_logitech.c, led_store, lines 1602-1662)
 * and from every led_write_led() call in the stock hal (re/ghidra/c/hal.c; the state machine
 * handlers led_<State>_<Event>, the tiny state entry actions at 0x43a20c-0x43a298 and
 * 0x43b87c-0x43b974, and the RF test loop at 0x406344). Value bits as the stock driver
 * reads them: bit 0 red lit, bit 1 red blinks, bit 2 green lit, bit 3 green blinks.
 *
 *  value  light                     written by hal                              night mode
 *  -----  ------------------------  ------------------------------------------  ----------
 *    0    dark                      (RF test loop only)                         dark
 *    1    red solid                 NetworkDown; ConfigSuccess/ConfigFailure     SHOWN
 *                                   with Wi-Fi down (outside extender mode);    (error)
 *                                   three state entry actions whose state is
 *                                   Unknown (NoConfig, UsbPower and Download
 *                                   are the candidates)
 *    2    red fast blink           nothing but the RF test loop                 off
 *    3    red slow blink           PairingStart (led_enable_pairing + write);   SHOWN
 *                                   two more entry actions, state Unknown       (pairing)
 *                                   (Sync is a candidate)
 *    4    green solid              NetworkUp; ConfigSuccess/ConfigFailure with  off
 *                                   Wi-Fi up, or in extender mode               (idle)
 *    5    red+green solid          nothing found (RF test loop at most)        off, Unknown
 *    6    green flash              Idle IrFired with Wi-Fi up or in extender    off
 *                                   mode (led_Idle_IrFired, hal.c 34853)        (IR fire)
 *    7    red+green solid          nothing found                                off, Unknown
 *    8    green fast blink         nothing found                                off, Unknown
 *    9    red flash                Idle IrFired with Wi-Fi down; IrFired in     off
 *                                   the Start and UsbPower states               (IR fire)
 *   10    red/green fast alternate Pinned onto EVERY hal write when factory     SHOWN
 *                                   data is missing (hal.c 570)            (hardware error)
 *   11    red solid                nothing found                                off, Unknown
 *   12    green slow blink         RF test loop only                            off
 *   13    red+green solid          nothing found                                off, Unknown
 *   14    green solid              nothing found                                off, Unknown
 *   15    red/green slow alternate TdeEnable state; pinned onto every hal       SHOWN
 *                                   write in factory test mode (hal.c 624)  (factory mode)
 *
 * Night mode is a whitelist: a value not in PIMENTO_NIGHT_SHOW is dark, so an Unknown value
 * is off. Values 1 and 10 are the red error states and are always shown. 3 is the pairing
 * blink: the user started it and it is short. 15 is shown because it can only mean factory
 * test mode, an abnormal state (the 6.18 driver reports tde as constant 0, so it is
 * unreachable in normal use). "Find my hub" is not in this table: it uses led_find, which
 * hal never writes and which night mode does not filter.
 *
 * The 6.18 driver renders 6 and 9 as the steady colour (the stock driver delayed the colour by
 * about 0.3 s after a dark start); that is outside this change.
 */
#ifndef HARMONY_PIMENTO_POLICY_H
#define HARMONY_PIMENTO_POLICY_H

#define PIMENTO_LED_MAX		15

/* Values night mode lets through: 1 (red solid), 3 (red slow blink), 10, 15 */
#define PIMENTO_NIGHT_SHOW	((1u << 1) | (1u << 3) | (1u << 10) | (1u << 15))

/* How long "Find my hub" (led_find) holds the light before it returns to the hal state */
#define PIMENTO_FIND_MS		10000

/* The value the light shows for hal's value v while night mode is on: v, or 0 (dark). */
static inline int pimento_night_filter(int v)
{
	if (v < 0 || v > PIMENTO_LED_MAX)
		return 0;
	return (PIMENTO_NIGHT_SHOW >> v) & 1 ? v : 0;
}

/*
 * The value the light shows. hal_value is the last value hal wrote to led (kept, never
 * rewritten, so turning night mode off restores it); find_active and find_value are the
 * "Find my hub" override, which wins over everything and ignores night mode.
 */
static inline int pimento_shown_value(int hal_value, int night, int find_active, int find_value)
{
	if (find_active)
		return find_value;
	return night ? pimento_night_filter(hal_value) : hal_value;
}

#endif
