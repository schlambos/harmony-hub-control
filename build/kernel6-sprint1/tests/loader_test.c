// SPDX-License-Identifier: GPL-2.0
/*
 * Host unit test for initramfs/loader-init.c:
 *   - 2-second GPIO11 recovery button window + LED blink + debounce
 *   - Cold-boot factoryreset gesture isolation (skips recovery window, never
 *     hijacks factoryreset into recovery)
 *   - Layout R missing/corrupt stage-2 -> mtd2 recovery kexec (header + full CRC32)
 *   - Corrupt mtd2 recovery (bit flip in payload failing full CRC32) -> fault_halt
 *   - Stock map ("cache" + "kernel2") -> missing stage-2 still halts without
 *     touching stock mtd2
 *
 *   cc -Wall -Wextra -Werror -I build/kernel6-sprint1/initramfs \
 *      -o /tmp/loader_test build/kernel6-sprint1/tests/loader_test.c && /tmp/loader_test
 */
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Minimal Linux GPIO v2 & kexec UAPI structs for host testing (portable on macOS/Linux). */
#define GPIO_V2_LINE_FLAG_ACTIVE_LOW	(1ULL << 1)
#define GPIO_V2_LINE_FLAG_INPUT		(1ULL << 2)
#define GPIO_V2_LINE_FLAG_OUTPUT	(1ULL << 3)
#define GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES 2U
#define GPIO_V2_GET_LINE_IOCTL		0x1001UL
#define GPIO_V2_LINE_GET_VALUES_IOCTL	0x1002UL
#define GPIO_V2_LINE_SET_VALUES_IOCTL	0x1003UL
#define KEXEC_ARCH_MIPS			(8 << 16)
#define MS_RDONLY 1
#define MS_NOSUID 2
#define MS_NODEV  4
#define MS_NOEXEC 8

struct gpio_v2_line_attribute {
	uint32_t id;
	uint32_t padding;
	uint64_t values;
};
struct gpio_v2_line_config_attribute {
	struct gpio_v2_line_attribute attr;
	uint64_t mask;
};
struct gpio_v2_line_config {
	uint64_t flags;
	uint32_t num_attrs;
	uint32_t padding[5];
	struct gpio_v2_line_config_attribute attrs[10];
};
struct gpio_v2_line_request {
	uint32_t offsets[64];
	char consumer[32];
	struct gpio_v2_line_config config;
	uint32_t num_lines;
	uint32_t event_buffer_size;
	uint32_t padding[5];
	int32_t fd;
};
struct gpio_v2_line_values {
	uint64_t bits;
	uint64_t mask;
};
struct kexec_segment {
	const void *buf;
	size_t bufsz;
	const void *mem;
	size_t memsz;
};

/* Minimal SHA-256 stub (we test stage-2 hash checks via real sha256 or deterministic stub).
 * For loader_test we embed a real compact SHA-256 implementation matching sha256_i.h. */
struct sha256_state {
	uint32_t state[8];
	uint64_t bitlen;
	uint8_t buf[64];
	size_t buflen;
};
static const uint32_t k256[64] = {
	0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
	0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
	0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
	0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
	0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
	0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
	0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
	0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256_transform(struct sha256_state *s, const uint8_t b[64])
{
	uint32_t w[64], a, b0, c, d, e, f, g, h, t1, t2;
	for (int i = 0; i < 16; i++)
		w[i] = ((uint32_t)b[4*i]<<24)|((uint32_t)b[4*i+1]<<16)|((uint32_t)b[4*i+2]<<8)|b[4*i+3];
	for (int i = 16; i < 64; i++) {
		uint32_t s0 = rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
		uint32_t s1 = rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
		w[i] = w[i-16] + s0 + w[i-7] + s1;
	}
	a=s->state[0]; b0=s->state[1]; c=s->state[2]; d=s->state[3];
	e=s->state[4]; f=s->state[5]; g=s->state[6]; h=s->state[7];
	for (int i = 0; i < 64; i++) {
		uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
		uint32_t ch = (e&f)^((~e)&g);
		t1 = h + S1 + ch + k256[i] + w[i];
		uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
		uint32_t maj = (a&b0)^(a&c)^(b0&c);
		t2 = S0 + maj;
		h=g; g=f; f=e; e=d+t1; d=c; c=b0; b0=a; a=t1+t2;
	}
	s->state[0]+=a; s->state[1]+=b0; s->state[2]+=c; s->state[3]+=d;
	s->state[4]+=e; s->state[5]+=f; s->state[6]+=g; s->state[7]+=h;
}
static void sha256_init(struct sha256_state *s)
{
	static const uint32_t iv[8] = {
		0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
		0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
	};
	memcpy(s->state, iv, sizeof(iv));
	s->bitlen = 0;
	s->buflen = 0;
}
static int sha256_process(struct sha256_state *s, const unsigned char *in, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		s->buf[s->buflen++] = in[i];
		if (s->buflen == 64) {
			sha256_transform(s, s->buf);
			s->bitlen += 512;
			s->buflen = 0;
		}
	}
	return 0;
}
static int sha256_done(struct sha256_state *s, unsigned char out[32])
{
	uint64_t total = s->bitlen + s->buflen * 8;
	s->buf[s->buflen++] = 0x80;
	if (s->buflen > 56) {
		while (s->buflen < 64) s->buf[s->buflen++] = 0;
		sha256_transform(s, s->buf);
		s->buflen = 0;
	}
	while (s->buflen < 56) s->buf[s->buflen++] = 0;
	for (int i = 7; i >= 0; i--)
		s->buf[56 + (7 - i)] = (uint8_t)(total >> (i * 8));
	sha256_transform(s, s->buf);
	for (int i = 0; i < 8; i++) {
		out[4*i]   = (uint8_t)(s->state[i] >> 24);
		out[4*i+1] = (uint8_t)(s->state[i] >> 16);
		out[4*i+2] = (uint8_t)(s->state[i] >> 8);
		out[4*i+3] = (uint8_t)(s->state[i]);
	}
	return 0;
}

/* Mock state */
#define FD_CMDLINE	200
#define FD_PROCMTD	201
#define FD_GPIOCHIP	202
#define FD_GPIO_LED	203
#define FD_GPIO_BTN	204
#define FD_ACTIVE	205
#define FD_MANIFEST	206
#define FD_STAGE2	207
#define FD_RECOVERY	208
#define FD_REQUEST	209

static const char *m_cmdline;
static const char *m_procmtd;
static uint8_t m_stage2_uimg[8192];
static size_t m_stage2_len;
static char m_stage2_id[65];
static char m_stage2_manifest[128];
static int m_have_stage2;
static int m_have_request;
static const char m_request_text[] = "recovery\n";
static uint8_t m_rec_uimg[8192];
static size_t m_rec_len;
static size_t m_pos[220];

static int m_btn_pattern[32]; /* 1 = pressed, 0 = released, -1 = read error */
static int m_btn_poll_idx;
static int m_chip_open_fail;
static int m_btn_line_fail;
static int m_led_toggles;
static uint64_t m_last_led;
static int m_fault_led_lit;
static int m_sleep_ms_total;

static jmp_buf m_jump;
static int m_outcome; /* 1 = kexec, 2 = halt */
static uint32_t m_kexec_entry;
static char m_kexec_cmdline[512];
static char m_log_buf[8192];

static void loader_host_log(const char *line)
{
	size_t cur = strlen(m_log_buf);
	size_t add = strlen(line);
	if (cur + add + 1 < sizeof(m_log_buf))
		memcpy(m_log_buf + cur, line, add + 1);
}

static void loader_host_halt(const char *reason)
{
	(void)reason;
	m_outcome = 2;
	longjmp(m_jump, 2);
}

static void loader_msleep(unsigned int ms) { m_sleep_ms_total += (int)ms; }

static long loader_kexec_load(unsigned long entry, unsigned long nr_segs,
			      struct kexec_segment *segs, unsigned long flags)
{
	(void)entry; (void)flags;
	if (nr_segs != 2) return -1;
	const uint8_t *purg = (const uint8_t *)segs[0].buf;
	const uint32_t *code = (const uint32_t *)purg;
	m_kexec_entry = ((code[6] & 0xffffU) << 16) | (code[7] & 0xffffU);
	snprintf(m_kexec_cmdline, sizeof(m_kexec_cmdline), "%s", (const char *)(purg + 0x100));
	return 0;
}

static void loader_reboot_kexec(void)
{
	m_outcome = 1;
	longjmp(m_jump, 1);
}

static int mock_mount(const char *src, const char *tgt, const char *fs, unsigned long fl, const void *d)
{
	(void)src; (void)tgt; (void)fs; (void)fl; (void)d;
	return 0;
}
static int mock_umount2(const char *tgt, int fl) { (void)tgt; (void)fl; return 0; }

static int mock_open(const char *path, int flags, ...)
{
	(void)flags;
	if (!strcmp(path, "/proc/cmdline")) { m_pos[FD_CMDLINE] = 0; return FD_CMDLINE; }
	if (!strcmp(path, "/proc/mtd"))     { m_pos[FD_PROCMTD] = 0; return FD_PROCMTD; }
	if (!strcmp(path, "/dev/gpiochip0")) {
		if (m_chip_open_fail) { errno = ENODEV; return -1; }
		return FD_GPIOCHIP;
	}
	if (!strcmp(path, "/dev/mtd2ro") || !strcmp(path, "/dev/mtd2")) {
		m_pos[FD_RECOVERY] = 0;
		return FD_RECOVERY;
	}
	if (m_have_request >= 1 && !strcmp(path, "/mnt/k6-store/kernel6/boot/recovery-request")) {
		m_pos[FD_REQUEST] = 0;
		return FD_REQUEST;
	}
	if (m_have_stage2 && !strcmp(path, "/mnt/k6-store/kernel6/boot/active")) {
		m_pos[FD_ACTIVE] = 0;
		return FD_ACTIVE;
	}
	if (m_have_stage2 && strstr(path, "/SHA256SUMS")) {
		m_pos[FD_MANIFEST] = 0;
		return FD_MANIFEST;
	}
	if (m_have_stage2 && strstr(path, "/kernel.uImage")) {
		m_pos[FD_STAGE2] = 0;
		return FD_STAGE2;
	}
	errno = ENOENT;
	return -1;
}

static int mock_close(int fd) { (void)fd; return 0; }

static int mock_fstat(int fd, struct stat *st)
{
	memset(st, 0, sizeof(*st));
	st->st_mode = S_IFREG | 0644;
	if (fd == FD_STAGE2) {
		st->st_size = (off_t)m_stage2_len;
		return 0;
	}
	return -1;
}

static ssize_t copy_slice(const void *src, size_t len, size_t *pos, void *dst, size_t count)
{
	size_t avail = len > *pos ? len - *pos : 0;
	size_t n = count < avail ? count : avail;
	if (n) memcpy(dst, (const uint8_t *)src + *pos, n);
	*pos += n;
	return (ssize_t)n;
}

static ssize_t mock_read(int fd, void *dst, size_t count)
{
	if (fd == FD_CMDLINE) return copy_slice(m_cmdline, strlen(m_cmdline), &m_pos[fd], dst, count);
	if (fd == FD_PROCMTD) return copy_slice(m_procmtd, strlen(m_procmtd), &m_pos[fd], dst, count);
	if (fd == FD_ACTIVE)  return copy_slice(m_stage2_id, strlen(m_stage2_id), &m_pos[fd], dst, count);
	if (fd == FD_MANIFEST) return copy_slice(m_stage2_manifest, strlen(m_stage2_manifest), &m_pos[fd], dst, count);
	if (fd == FD_STAGE2)  return copy_slice(m_stage2_uimg, m_stage2_len, &m_pos[fd], dst, count);
	if (fd == FD_RECOVERY) return copy_slice(m_rec_uimg, m_rec_len, &m_pos[fd], dst, count);
	if (fd == FD_REQUEST) {
		if (m_have_request == 2)
			return 0;
		return copy_slice(m_request_text, strlen(m_request_text), &m_pos[fd], dst, count);
	}
	return -1;
}

static int mock_ioctl(int fd, unsigned long req, ...)
{
	va_list ap;
	void *arg;
	va_start(ap, req);
	arg = va_arg(ap, void *);
	va_end(ap);

	if (fd == FD_GPIOCHIP && req == GPIO_V2_GET_LINE_IOCTL) {
		struct gpio_v2_line_request *r = (struct gpio_v2_line_request *)arg;
		if (r->num_lines == 2 && r->offsets[0] == 1 && r->offsets[1] == 17) {
			r->fd = FD_GPIO_LED;
			if (!strcmp(r->consumer, "k6-loader-fault"))
				m_fault_led_lit = 1;
			return 0;
		}
		if (r->num_lines == 1 && r->offsets[0] == 11) {
			if (m_btn_line_fail) { errno = EBUSY; return -1; }
			r->fd = FD_GPIO_BTN;
			return 0;
		}
	}
	if (fd == FD_GPIO_LED && req == GPIO_V2_LINE_SET_VALUES_IOCTL) {
		struct gpio_v2_line_values *v = (struct gpio_v2_line_values *)arg;
		if (v->bits != m_last_led) {
			m_led_toggles++;
			m_last_led = v->bits;
		}
		return 0;
	}
	if (fd == FD_GPIO_BTN && req == GPIO_V2_LINE_GET_VALUES_IOCTL) {
		struct gpio_v2_line_values *v = (struct gpio_v2_line_values *)arg;
		int idx = m_btn_poll_idx < 32 ? m_btn_poll_idx++ : 31;
		if (m_btn_pattern[idx] < 0) { errno = EIO; return -1; }
		v->bits = m_btn_pattern[idx] ? 1ULL : 0ULL;
		return 0;
	}
	return -1;
}

#define K6_LOADER_HOST_TEST
#define open mock_open
#define close mock_close
#define read mock_read
#define fstat mock_fstat
#define ioctl mock_ioctl
#define mount mock_mount
#define umount2 mock_umount2
/* Avoid colliding with sha256_i.h since we provided real sha256 above. */
#define SHA256_I_H
#include "../initramfs/loader-init.c"
#undef open
#undef close
#undef read
#undef fstat
#undef ioctl
#undef mount
#undef umount2

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static size_t make_uimage(uint8_t *out, uint32_t load, uint32_t entry, const char *name,
			  uint8_t fill, size_t payload_len)
{
	memset(out, 0, 64);
	memset(out + 64, fill, payload_len);
	put_be32(out + 0, UIMAGE_MAGIC);
	put_be32(out + 12, (uint32_t)payload_len);
	put_be32(out + 16, load);
	put_be32(out + 20, entry);
	put_be32(out + 24, crc32_ieee(out + 64, payload_len));
	out[28] = IH_OS_LINUX;
	out[29] = IH_ARCH_MIPS;
	out[30] = IH_TYPE_KERNEL;
	out[31] = IH_COMP_NONE;
	snprintf((char *)(out + 32), 32, "%s", name);
	put_be32(out + 4, crc32_ieee(out, 64));
	return 64 + payload_len;
}

static void hex_sha256(const void *data, size_t len, char out[65])
{
	static const char hex[] = "0123456789abcdef";
	struct sha256_state st;
	unsigned char d[32];
	sha256_init(&st);
	sha256_process(&st, (const unsigned char *)data, len);
	sha256_done(&st, d);
	for (int i = 0; i < 32; i++) {
		out[2*i] = hex[d[i] >> 4];
		out[2*i + 1] = hex[d[i] & 15];
	}
	out[64] = '\0';
}

static void setup_valid_images(void)
{
	char khash[65];
	m_stage2_len = make_uimage(m_stage2_uimg, 0x80060000U, 0x80060100U, "Linux-6.18.65-k6s2", 0x11, 2048);
	hex_sha256(m_stage2_uimg, m_stage2_len, khash);
	snprintf(m_stage2_manifest, sizeof(m_stage2_manifest), "%s  kernel.uImage\n", khash);
	hex_sha256(m_stage2_manifest, strlen(m_stage2_manifest), m_stage2_id);
	m_rec_len = make_uimage(m_rec_uimg, 0x80060000U, 0x80060200U, "Linux-6.18.65-recovery", 0x22, 4096);
	m_have_stage2 = 1;
	m_have_request = 0;
	m_chip_open_fail = 0;
	m_btn_line_fail = 0;
}

static int run_case(void)
{
	m_btn_poll_idx = 0;
	m_led_toggles = 0;
	m_last_led = 0;
	m_fault_led_lit = 0;
	m_sleep_ms_total = 0;
	m_outcome = 0;
	m_kexec_entry = 0;
	m_kexec_cmdline[0] = '\0';
	m_log_buf[0] = '\0';
	int r = setjmp(m_jump);
	if (r == 0)
		loader_run();
	return m_outcome;
}

static const char MTD_STOCK[] =
	"dev:    size   erasesize  name\n"
	"mtd0: 00010000 00010000 \"u-boot\"\n"
	"mtd1: 000f0000 00010000 \"kernel\"\n"
	"mtd2: 000f0000 00010000 \"kernel2\"\n"
	"mtd5: 00500000 00010000 \"cache\"\n";

static const char MTD_LAYOUT_R[] =
	"dev:    size   erasesize  name\n"
	"mtd0: 00010000 00010000 \"u-boot\"\n"
	"mtd1: 000f0000 00010000 \"loader\"\n"
	"mtd2: 001b0000 00010000 \"recovery\"\n"
	"mtd5: 004a0000 00010000 \"store\"\n";

#define ASSERT(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: %s\n--- log ---\n%s\n", msg, m_log_buf); \
		return 1; \
	} \
} while (0)

int main(void)
{
	/* Case 1: Stock map, missing stage-2 -> fault_halt (never kexecs mtd2 stock). */
	setup_valid_images();
	m_procmtd = MTD_STOCK;
	m_cmdline = "mem=64M console=none";
	m_have_stage2 = 0;
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 2 && m_fault_led_lit == 1, "stock map missing stage-2 must fault_halt");
	ASSERT(m_sleep_ms_total == 0, "stock map must not run 2 s Layout R button window");

	/* Case 2: Layout R, cold-boot factoryreset with GPIO11 HELD THROUGH the
	 * solid-amber confirmation window -> kexec stage-2 with factoryreset intact. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1; /* button held continuously */
	ASSERT(run_case() == 1, "factoryreset hold must kexec stage-2");
	ASSERT(m_kexec_entry == 0x80060100U, "factoryreset hold must enter stage-2, NOT recovery");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") != NULL, "factoryreset must reach stage-2");
	ASSERT(m_btn_poll_idx == 20, "confirmation window must sample Pair for the full 2 s");
	ASSERT(m_sleep_ms_total == 2000, "confirmation window lasts 2 s");

	/* Case 2b: cold-boot factoryreset, then Pair RELEASED during the
	 * confirmation window -> strip factoryreset and kexec mtd2 recovery, so a
	 * user reaching for recovery cannot wipe mtd4 by accident. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	for (int i = 0; i < 5; i++) m_btn_pattern[i] = 1; /* held at power-on, then released */
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "released Pair must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped before recovery kexec");
	ASSERT(strstr(m_log_buf, "Pair released during factoryreset confirmation") != NULL, "log release-for-recovery");
	ASSERT(m_led_toggles <= 2, "confirmation LED is solid amber, not the blinking recovery window");

	/* Case 3: Layout R, normal boot (no press) -> blinks LED for 2 s, boots stage-2. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M";
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060100U, "normal Layout R boot must enter stage-2");
	ASSERT(m_sleep_ms_total == 2000 && m_led_toggles >= 8, "2 s window must blink LED and wait 2000 ms");

	/* Case 4: Layout R, 1-tick bounce -> debounced/ignored, still boots stage-2. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	m_btn_pattern[5] = 1; /* single-tick glitch */
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060100U, "single-tick glitch must not trigger recovery");

	/* Case 5: Layout R, Pair pressed during 2 s window -> kexecs mtd2 recovery! */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	m_btn_pattern[4] = 1;
	m_btn_pattern[5] = 1;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "button during 2 s window must kexec mtd2 recovery");
	ASSERT(strstr(m_log_buf, "Pair button pressed during 2 s loader window") != NULL, "log button trigger");

	/* Case 6: Layout R, missing stage-2 -> falls back to mtd2 recovery! */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_have_stage2 = 0;
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "missing stage-2 must kexec mtd2 recovery");

	/* Case 7: Layout R, corrupt stage-2 -> falls back to mtd2 recovery! */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_stage2_uimg[100] ^= 0xff; /* breaks SHA-256 */
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "corrupt stage-2 must kexec mtd2 recovery");

	/* Case 8: Layout R, corrupt stage-2 AND 1-bit flip in mtd2 recovery tail -> fault_halt red LED! */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_have_stage2 = 0;
	m_rec_uimg[m_rec_len - 1] ^= 0x01; /* breaks full-length data CRC32 */
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 2 && m_fault_led_lit == 1, "corrupt mtd2 recovery must fault_halt with red LED");
	ASSERT(strstr(m_log_buf, "mtd2 recovery uImage header or CRC invalid") != NULL, "log recovery CRC failure");

	/* Case 9: one-shot recovery-request on the store beats a valid stage-2. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_have_request = 1;
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "recovery-request must kexec mtd2 recovery ahead of stage-2");
	ASSERT(strstr(m_log_buf, "recovery-request on store") != NULL, "log recovery-request priority");

	/* Case 10: recovery-request is honored even when stage-2 is corrupt. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_have_request = 1;
	m_stage2_uimg[100] ^= 0xff;
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "recovery-request with corrupt stage-2 must reach recovery");

	/* Case 11: an empty recovery-request file (torn write) is not honored. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_have_request = 2;
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060100U, "empty recovery-request must boot stage-2 normally");

	/* Case 12: cold factoryreset but the GPIO chip cannot be opened. Failure
	 * to sample Pair is not confirmation: strip the flag, enter recovery. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	m_chip_open_fail = 1;
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "GPIO chip open failure must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped when the GPIO chip cannot be opened");

	/* Case 13: cold factoryreset but the Pair line cannot be acquired. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	m_btn_line_fail = 1;
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "Pair line acquisition failure must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped when Pair cannot be acquired");

	/* Case 14: cold factoryreset with one isolated Pair read error. A failed
	 * sample is not a confirmed continuous hold. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1;
	m_btn_pattern[5] = -1;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "isolated Pair read error must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped after a Pair read error");

	/* Case 15: cold factoryreset with a Pair read error on the final sample. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1;
	m_btn_pattern[19] = -1;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "final-sample Pair read error must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped after a final-sample read error");

	/* Case 16: cold factoryreset, release first seen on the final sample.
	 * One released sample at t=19 cannot complete the debounce, and must
	 * not count as a hold through the window. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1;
	m_btn_pattern[19] = 0;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "release on the final sample must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped when release is first seen on the final sample");

	/* Case 16b: cold factoryreset with a single released sample in the
	 * middle of the window, then Pair pressed again. The sampled hold was
	 * interrupted, so confirmation is cancelled even though the window
	 * ends pressed. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = HUB_DT_BOOTARGS_PREFIX "mem=64M factoryreset";
	for (int i = 0; i < 32; i++) m_btn_pattern[i] = 1;
	m_btn_pattern[10] = 0;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "interrupted Pair hold must enter mtd2 recovery, NOT stage-2");
	ASSERT(strstr(m_kexec_cmdline, "factoryreset") == NULL, "factoryreset must be stripped when the sampled hold is interrupted");

	/* Case 17: a genuine recovery-request handoff is marked on the outgoing
	 * command line so recovery may clear the request; ordinary recovery
	 * entry (Case 18) and stage-2 boots must not carry the marker. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	m_have_request = 1;
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "recovery-request must reach mtd2 recovery (marker case)");
	ASSERT(strstr(m_kexec_cmdline, "k6.recovery_request=1") != NULL, "genuine recovery-request handoff must be marked for recovery");

	/* Case 18: Pair-window recovery entry is not a request handoff. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M";
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	m_btn_pattern[4] = 1;
	m_btn_pattern[5] = 1;
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060200U, "button window must reach mtd2 recovery (no-marker case)");
	ASSERT(strstr(m_kexec_cmdline, "k6.recovery_request=1") == NULL, "ordinary recovery entry must not be marked as a request handoff");

	/* Case 19: a marker already present on the incoming command line is not
	 * a loader handoff and must not survive into the next kernel. */
	setup_valid_images();
	m_procmtd = MTD_LAYOUT_R;
	m_cmdline = "mem=64M k6.recovery_request=1";
	memset(m_btn_pattern, 0, sizeof(m_btn_pattern));
	ASSERT(run_case() == 1 && m_kexec_entry == 0x80060100U, "incoming marker alone must boot stage-2 normally");
	ASSERT(strstr(m_kexec_cmdline, "k6.recovery_request=1") == NULL, "incoming recovery-request marker must be stripped by the loader");

	printf("ok: loader 2s button window, factoryreset confirmation/release guard, recovery-request priority, mtd2 recovery fallback, and full-CRC fault_halt\n");
	return 0;
}
