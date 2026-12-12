// SPDX-License-Identifier: GPL-2.0
/*
 * Layout R mtd2 recovery HTTP API (BusyBox httpd CGI at /www/cgi-bin/api).
 *
 * Proxied via /etc/httpd.conf:
 *   GET  /status             -> JSON status (layout, partitions, SSH state)
 *   POST /flash/<partition>  -> verify image + flash (loader, recovery, root,
 *                               stage2, core, dongle, data, store)
 *   POST /restore-stock      -> verify ustar backup tar + restore stock 2.6.31 map
 *   POST /reboot             -> sync + reboot
 *
 * Pre-write verification enforced before erasing a single flash byte:
 *   - u-boot (mtd0) and mfg (mtd6) are unconditionally refused (403).
 *   - Kernel uImages (loader, recovery, stage2): magic, header CRC32, full-length
 *     data CRC32, MIPS/Linux/Kernel/LZMA|NONE, LZMA header sanity, per-partition
 *     size limit, wrong-partition ih_name guard, optional X-Sha256 / ?sha256=.
 *   - SquashFS images (root, core, dongle): required X-Sha256 / ?sha256=, SquashFS
 *     4.0 LE magic ("hsqs"), compression type, superblock bytes_used <= file size,
 *     per-partition size limit (and 512 KiB reserve on mtd5 packs).
 *   - Raw flash writes go through /sbin/mtdflash (header-last ordering).
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#ifndef K6_RECOVERY_API_HOST_TEST
#include <sys/mount.h>
#include <sys/reboot.h>
#endif
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define BLOCK_SZ		0x10000U
#define UIMAGE_MAGIC		0x27051956U
#define SQUASHFS_MAGIC		0x73717368U	/* "hsqs" LE */
#define SQUASHFS_COMP_LZMA	2U
#define SQUASHFS_COMP_XZ	4U
#define IH_OS_LINUX		5
#define IH_ARCH_MIPS		5
#define IH_TYPE_KERNEL		2
#define IH_COMP_NONE		0
#define IH_COMP_LZMA		3
#define MAX_UNCOMP_KERNEL	(24U * 1024U * 1024U)
#define CACHE_FLOOR_KIB		512U

#ifndef MTDFLASH_BIN
#define MTDFLASH_BIN		"/sbin/mtdflash"
#endif
#ifndef PROC_MTD_PATH
#define PROC_MTD_PATH		"/proc/mtd"
#endif
#ifndef SYS_MTD_FMT
#define SYS_MTD_FMT		"/sys/class/mtd/mtd%u/flags"
#endif
#ifndef SSH_STATE_PATH
#define SSH_STATE_PATH		"/var/run/recovery-ssh-state"
#endif
#ifndef TMP_DIR
#define TMP_DIR			"/tmp"
#endif

/* ---- Compact standalone SHA-256 ---------------------------------------- */
struct sha256_ctx {
	uint32_t state[8];
	uint64_t bitlen;
	uint8_t buf[64];
	size_t buflen;
};

static const uint32_t sha256_k[64] = {
	0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
	0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
	0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
	0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
	0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
	0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
	0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
	0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U
};

static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_transform(struct sha256_ctx *s, const uint8_t b[64])
{
	uint32_t w[64], a, b0, c, d, e, f, g, h, t1, t2;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)b[4*i] << 24) | ((uint32_t)b[4*i+1] << 16) |
		       ((uint32_t)b[4*i+2] << 8) | b[4*i+3];
	for (i = 16; i < 64; i++) {
		uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
		uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
		w[i] = w[i-16] + s0 + w[i-7] + s1;
	}
	a = s->state[0]; b0 = s->state[1]; c = s->state[2]; d = s->state[3];
	e = s->state[4]; f = s->state[5]; g = s->state[6]; h = s->state[7];
	for (i = 0; i < 64; i++) {
		uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
		uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
		t1 = h + S1 + ch + sha256_k[i] + w[i];
		t2 = S0 + maj;
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b0; b0 = a; a = t1 + t2;
	}
	s->state[0] += a; s->state[1] += b0; s->state[2] += c; s->state[3] += d;
	s->state[4] += e; s->state[5] += f;  s->state[6] += g; s->state[7] += h;
}

static void sha256_init(struct sha256_ctx *s)
{
	static const uint32_t iv[8] = {
		0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,
		0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U
	};
	memcpy(s->state, iv, sizeof(iv));
	s->bitlen = 0;
	s->buflen = 0;
}

static void sha256_update(struct sha256_ctx *s, const uint8_t *in, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		s->buf[s->buflen++] = in[i];
		if (s->buflen == 64) {
			sha256_transform(s, s->buf);
			s->bitlen += 512;
			s->buflen = 0;
		}
	}
}

static void sha256_final_hex(struct sha256_ctx *s, char out[65])
{
	static const char hex[] = "0123456789abcdef";
	uint64_t total = s->bitlen + s->buflen * 8;
	uint8_t digest[32];
	int i;

	s->buf[s->buflen++] = 0x80;
	if (s->buflen > 56) {
		while (s->buflen < 64)
			s->buf[s->buflen++] = 0;
		sha256_transform(s, s->buf);
		s->buflen = 0;
	}
	while (s->buflen < 56)
		s->buf[s->buflen++] = 0;
	for (i = 7; i >= 0; i--)
		s->buf[56 + (7 - i)] = (uint8_t)(total >> (i * 8));
	sha256_transform(s, s->buf);
	for (i = 0; i < 8; i++) {
		digest[4*i]   = (uint8_t)(s->state[i] >> 24);
		digest[4*i+1] = (uint8_t)(s->state[i] >> 16);
		digest[4*i+2] = (uint8_t)(s->state[i] >> 8);
		digest[4*i+3] = (uint8_t)(s->state[i]);
	}
	for (i = 0; i < 32; i++) {
		out[2*i]   = hex[digest[i] >> 4];
		out[2*i+1] = hex[digest[i] & 15];
	}
	out[64] = '\0';
}

static int sha256_file_hex(const char *path, char out[65])
{
	uint8_t buf[16384];
	struct sha256_ctx ctx;
	ssize_t n;
	int fd = open(path, O_RDONLY | O_NOFOLLOW);

	if (fd < 0)
		return -1;
	sha256_init(&ctx);
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		sha256_update(&ctx, buf, (size_t)n);
	close(fd);
	if (n < 0)
		return -1;
	sha256_final_hex(&ctx, out);
	return 0;
}

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p)
{
	return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
	size_t i;
	int bit;

	for (i = 0; i < len; i++) {
		crc ^= data[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)-(int32_t)(crc & 1U));
	}
	return crc;
}

/* ---- Partition table from /proc/mtd ------------------------------------ */
struct mtd_part {
	unsigned int index;
	uint32_t offset;
	uint32_t size;
	uint32_t erasesize;
	char label[32];
	int writable;
};

static int load_mtd_table(struct mtd_part *parts, int max_parts)
{
	char line[160], name[32], fpath[64];
	unsigned int num, sz, esz, flags;
	uint32_t off = 0;
	int count = 0;
	FILE *f = fopen(PROC_MTD_PATH, "r");

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f) && count < max_parts) {
		if (sscanf(line, "mtd%u: %x %x \"%31[^\"]\"", &num, &sz, &esz, name) == 4) {
			struct mtd_part *p = &parts[count++];
			FILE *ff;

			p->index = num;
			p->offset = off;
			p->size = sz;
			p->erasesize = esz;
			snprintf(p->label, sizeof(p->label), "%s", name);
			p->writable = (strcmp(name, "u-boot") != 0 && strcmp(name, "mfg") != 0);
			snprintf(fpath, sizeof(fpath), SYS_MTD_FMT, num);
			ff = fopen(fpath, "r");
			if (ff) {
				if (fscanf(ff, "%x", &flags) == 1)
					p->writable = (flags & 0x400U) != 0;
				fclose(ff);
			}
			off += sz;
		}
	}
	fclose(f);
	return count;
}

static const struct mtd_part *find_part(const struct mtd_part *parts, int n,
					const char *l1, const char *l2)
{
	int i;

	for (i = 0; i < n; i++)
		if (!strcmp(parts[i].label, l1) || (l2 && !strcmp(parts[i].label, l2)))
			return &parts[i];
	return NULL;
}

/* ---- HTTP helpers ------------------------------------------------------ */
static void send_json(int code, const char *status_text, const char *json)
{
	printf("Status: %d %s\r\n"
	       "Content-Type: application/json\r\n"
	       "Cache-Control: no-store\r\n\r\n"
	       "%s\n", code, status_text, json);
	fflush(stdout);
}

static void send_err(int code, const char *status_text, const char *msg)
{
	char buf[512];
	size_t i, o = 0;

	o += (size_t)snprintf(buf + o, sizeof(buf) - o, "{\"ok\":false,\"error\":\"");
	for (i = 0; msg[i] && o + 4 < sizeof(buf); i++) {
		if (msg[i] == '"' || msg[i] == '\\')
			buf[o++] = '\\';
		if ((unsigned char)msg[i] >= 0x20)
			buf[o++] = msg[i];
	}
	snprintf(buf + o, sizeof(buf) - o, "\"}");
	send_json(code, status_text, buf);
}

static int normalize_sha256(const char *in, char out[65])
{
	int i;

	if (!in)
		return -1;
	for (i = 0; i < 64; i++) {
		char c = (char)tolower((unsigned char)in[i]);
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return -1;
		out[i] = c;
	}
	if (in[64] != '\0')
		return -1;
	out[64] = '\0';
	return 0;
}

static int query_param(const char *qs, const char *key, char *out, size_t out_sz)
{
	size_t klen = strlen(key);
	const char *p = qs;

	if (!qs || !*qs)
		return -1;
	while (*p) {
		const char *amp = strchr(p, '&');
		size_t plen = amp ? (size_t)(amp - p) : strlen(p);
		if (plen >= klen + 1 && !strncmp(p, key, klen) && p[klen] == '=') {
			size_t vlen = plen - (klen + 1);
			if (vlen >= out_sz)
				return -1;
			memcpy(out, p + klen + 1, vlen);
			out[vlen] = '\0';
			return 0;
		}
		if (!amp)
			break;
		p = amp + 1;
	}
	return -1;
}

static int get_expected_sha256(char out[65])
{
	const char *hdr = getenv("HTTP_X_SHA256");
	const char *qs = getenv("QUERY_STRING");
	char qval[80];

	if (hdr && *hdr)
		return normalize_sha256(hdr, out) == 0 ? 1 : -1;
	if (query_param(qs, "sha256", qval, sizeof(qval)) == 0)
		return normalize_sha256(qval, out) == 0 ? 1 : -1;
	return 0; /* not provided */
}

static int str_contains_ci(const char *hay, const char *needle)
{
	size_t nlen = strlen(needle);
	const char *p;

	if (!nlen)
		return 1;
	for (p = hay; *p; p++) {
		size_t i = 0;
		while (i < nlen && p[i] &&
		       tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
			i++;
		if (i == nlen)
			return 1;
	}
	return 0;
}

/* ---- Pre-write image verifiers ----------------------------------------- */
static int verify_uimage_file(const char *path, size_t max_bytes,
			      const char *must_have_name, const char *must_not_1,
			      const char *must_not_2, char *name_out, size_t name_sz,
			      char *err, size_t err_sz)
{
	uint8_t hdr[64], hdr_copy[64], buf[16384];
	uint32_t magic, hcrc, dsize, load_addr, entry_addr, dcrc, calc_crc;
	uint8_t os_, arch_, type_, comp_;
	struct stat st;
	size_t rem;
	ssize_t n;
	int fd = open(path, O_RDONLY | O_NOFOLLOW);

	if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		if (fd >= 0) close(fd);
		snprintf(err, err_sz, "cannot read uploaded uImage");
		return -1;
	}
	if ((size_t)st.st_size < 64 || (size_t)st.st_size > max_bytes) {
		close(fd);
		snprintf(err, err_sz, "uImage size %lu exceeds partition limit %lu",
			 (unsigned long)st.st_size, (unsigned long)max_bytes);
		return -1;
	}
	if (read(fd, hdr, 64) != 64) {
		close(fd);
		snprintf(err, err_sz, "short read on uImage header");
		return -1;
	}
	if (le32(hdr) == SQUASHFS_MAGIC) {
		close(fd);
		snprintf(err, err_sz, "wrong partition: SquashFS image refused for kernel slot");
		return -1;
	}
	magic = be32(hdr + 0);
	hcrc = be32(hdr + 4);
	dsize = be32(hdr + 12);
	load_addr = be32(hdr + 16);
	entry_addr = be32(hdr + 20);
	dcrc = be32(hdr + 24);
	os_ = hdr[28];
	arch_ = hdr[29];
	type_ = hdr[30];
	comp_ = hdr[31];

	memcpy(hdr_copy, hdr, 64);
	hdr_copy[4] = hdr_copy[5] = hdr_copy[6] = hdr_copy[7] = 0;
	if (magic != UIMAGE_MAGIC || (crc32_update(0xFFFFFFFFU, hdr_copy, 64) ^ 0xFFFFFFFFU) != hcrc) {
		close(fd);
		snprintf(err, err_sz, "invalid uImage magic or header CRC");
		return -1;
	}
	if (64ULL + (uint64_t)dsize != (uint64_t)st.st_size || dsize == 0) {
		close(fd);
		snprintf(err, err_sz, "uImage payload size mismatch");
		return -1;
	}
	if (os_ != IH_OS_LINUX || arch_ != IH_ARCH_MIPS || type_ != IH_TYPE_KERNEL ||
	    (comp_ != IH_COMP_LZMA && comp_ != IH_COMP_NONE)) {
		close(fd);
		snprintf(err, err_sz, "unsupported uImage os/arch/type/compression");
		return -1;
	}
	if (load_addr < 0x80060000U || load_addr >= 0x90000000U ||
	    (load_addr & 4095U) != 0 || entry_addr < load_addr) {
		close(fd);
		snprintf(err, err_sz, "uImage load/entry address out of range");
		return -1;
	}

	/* Extract ih_name (32 bytes, NUL-padded) and check partition match. */
	{
		char ih_name[33];
		memcpy(ih_name, hdr + 32, 32);
		ih_name[32] = '\0';
		if (name_out && name_sz)
			snprintf(name_out, name_sz, "%s", ih_name);
		if (must_have_name && !str_contains_ci(ih_name, must_have_name)) {
			close(fd);
			snprintf(err, err_sz, "wrong partition: uImage '%s' does not match slot (%s)",
				 ih_name, must_have_name);
			return -1;
		}
		if ((must_not_1 && str_contains_ci(ih_name, must_not_1)) ||
		    (must_not_2 && str_contains_ci(ih_name, must_not_2))) {
			close(fd);
			snprintf(err, err_sz, "wrong partition: uImage '%s' belongs to another slot",
				 ih_name);
			return -1;
		}
	}

	/* Verify full-length data CRC32 + LZMA header on the first chunk. */
	calc_crc = 0xFFFFFFFFU;
	rem = dsize;
	while (rem > 0) {
		size_t want = rem < sizeof(buf) ? rem : sizeof(buf);
		n = read(fd, buf, want);
		if (n <= 0) {
			close(fd);
			snprintf(err, err_sz, "short read verifying uImage payload");
			return -1;
		}
		if (rem == dsize && comp_ == IH_COMP_LZMA) {
			uint8_t props = buf[0];
			uint32_t dict = le32(buf + 1);
			uint64_t uncomp = le64(buf + 5);
			if ((size_t)n < 13 || props >= 225 ||
			    dict < 4096U || dict > 16U * 1024U * 1024U ||
			    uncomp == 0 || uncomp == ~0ULL || uncomp > MAX_UNCOMP_KERNEL) {
				close(fd);
				snprintf(err, err_sz, "invalid LZMA payload header");
				return -1;
			}
		}
		calc_crc = crc32_update(calc_crc, buf, (size_t)n);
		rem -= (size_t)n;
	}
	close(fd);
	if ((calc_crc ^ 0xFFFFFFFFU) != dcrc) {
		snprintf(err, err_sz, "uImage data CRC32 mismatch");
		return -1;
	}
	return 0;
}

static int verify_squashfs_file(const char *path, size_t max_bytes,
				int allow_lzma, int allow_xz,
				char *err, size_t err_sz)
{
	uint8_t sb[96];
	struct stat st;
	uint32_t magic;
	uint16_t comp, major, minor;
	uint64_t bytes_used;
	int fd = open(path, O_RDONLY | O_NOFOLLOW);

	if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		if (fd >= 0) close(fd);
		snprintf(err, err_sz, "cannot read uploaded SquashFS image");
		return -1;
	}
	if ((size_t)st.st_size < sizeof(sb) || (size_t)st.st_size > max_bytes) {
		close(fd);
		snprintf(err, err_sz, "SquashFS size %lu exceeds partition limit %lu",
			 (unsigned long)st.st_size, (unsigned long)max_bytes);
		return -1;
	}
	if (read(fd, sb, sizeof(sb)) != (ssize_t)sizeof(sb)) {
		close(fd);
		snprintf(err, err_sz, "short read on SquashFS superblock");
		return -1;
	}
	close(fd);
	if (be32(sb) == UIMAGE_MAGIC) {
		snprintf(err, err_sz, "wrong partition: uImage refused for SquashFS slot");
		return -1;
	}
	magic = le32(sb + 0);
	comp = le16(sb + 20);
	major = le16(sb + 28);
	minor = le16(sb + 30);
	bytes_used = le64(sb + 40);
	if (magic != SQUASHFS_MAGIC || major != 4 || minor != 0) {
		snprintf(err, err_sz, "invalid SquashFS 4.0 magic/version");
		return -1;
	}
	if (!((allow_xz && comp == SQUASHFS_COMP_XZ) || (allow_lzma && comp == SQUASHFS_COMP_LZMA))) {
		snprintf(err, err_sz, "unsupported SquashFS compression id %u", (unsigned)comp);
		return -1;
	}
	if (bytes_used < sizeof(sb) || bytes_used > (uint64_t)st.st_size) {
		snprintf(err, err_sz, "SquashFS bytes_used (%llu) exceeds upload size (%lu)",
			 (unsigned long long)bytes_used, (unsigned long)st.st_size);
		return -1;
	}
	return 0;
}

static int verify_jffs2_file(const char *path, size_t max_bytes, char *err, size_t err_sz)
{
	uint8_t head[4];
	struct stat st;
	int fd = open(path, O_RDONLY | O_NOFOLLOW);

	if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		if (fd >= 0) close(fd);
		snprintf(err, err_sz, "cannot read uploaded JFFS2 image");
		return -1;
	}
	if ((size_t)st.st_size < 4 || (size_t)st.st_size > max_bytes) {
		close(fd);
		snprintf(err, err_sz, "JFFS2 size %lu exceeds partition limit %lu",
			 (unsigned long)st.st_size, (unsigned long)max_bytes);
		return -1;
	}
	if (read(fd, head, 4) != 4) {
		close(fd);
		snprintf(err, err_sz, "short read on JFFS2 header");
		return -1;
	}
	close(fd);
	if (be32(head) == UIMAGE_MAGIC || le32(head) == SQUASHFS_MAGIC) {
		snprintf(err, err_sz, "wrong partition: kernel/SquashFS image refused for JFFS2 slot");
		return -1;
	}
	/* Big-endian JFFS2 node magic (0x1985) or clean erased flash (0xFFFF). */
	if (!((head[0] == 0x19 && head[1] == 0x85) || (head[0] == 0xff && head[1] == 0xff))) {
		snprintf(err, err_sz, "invalid JFFS2 BE magic (expected 0x1985 or 0xFFFF)");
		return -1;
	}
	return 0;
}

/* ---- Subprocess runner (mtdflash) -------------------------------------- */
static int run_mtdflash(char *const argv[], char *err, size_t err_sz)
{
	int pipefd[2];
	pid_t pid;
	int status = 0;

	if (pipe(pipefd) < 0) {
		snprintf(err, err_sz, "pipe failed");
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		snprintf(err, err_sz, "fork mtdflash failed");
		return -1;
	}
	if (pid == 0) {
		close(pipefd[0]);
		dup2(pipefd[1], 1);
		dup2(pipefd[1], 2);
		close(pipefd[1]);
		execv(MTDFLASH_BIN, argv);
		_exit(127);
	}
	close(pipefd[1]);
	{
		char out[256];
		ssize_t n, total = 0;
		while ((n = read(pipefd[0], out + total, sizeof(out) - 1 - (size_t)total)) > 0) {
			total += n;
			if (total >= (ssize_t)sizeof(out) - 1)
				break;
		}
		out[total] = '\0';
		close(pipefd[0]);
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
			;
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			snprintf(err, err_sz, "mtdflash failed: %.200s", total > 0 ? out : "non-zero exit");
			return -1;
		}
	}
	return 0;
}

/* ---- Streaming POST body reader with cap + SHA-256 --------------------- */
static int read_upload_body(const char *dst_path, size_t max_bytes,
			    size_t *len_out, char sha_out[65], char *err, size_t err_sz)
{
	const char *cl_str = getenv("CONTENT_LENGTH");
	unsigned long cl = 0;
	char *end = NULL;
	uint8_t buf[16384];
	struct sha256_ctx ctx;
	size_t got = 0;
	int fd;

	if (!cl_str || !*cl_str) {
		snprintf(err, err_sz, "missing Content-Length header");
		return -1;
	}
	cl = strtoul(cl_str, &end, 10);
	if (!end || *end != '\0' || cl == 0) {
		snprintf(err, err_sz, "invalid or empty Content-Length");
		return -1;
	}
	if (cl > max_bytes) {
		snprintf(err, err_sz, "upload size %lu exceeds limit %lu",
			 cl, (unsigned long)max_bytes);
		return -1;
	}

	fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0) {
		snprintf(err, err_sz, "cannot create temp upload file");
		return -1;
	}
	sha256_init(&ctx);
	while (got < cl) {
		size_t want = (cl - got) < sizeof(buf) ? (cl - got) : sizeof(buf);
		ssize_t r = read(0, buf, want);
		if (r <= 0) {
			close(fd);
			unlink(dst_path);
			snprintf(err, err_sz, "truncated POST body (%lu of %lu bytes)",
				 (unsigned long)got, cl);
			return -1;
		}
		sha256_update(&ctx, buf, (size_t)r);
		{
			ssize_t put = 0;
			while (put < r) {
				ssize_t w = write(fd, buf + put, (size_t)(r - put));
				if (w <= 0) {
					close(fd);
					unlink(dst_path);
					snprintf(err, err_sz, "temp upload write failed (RAM full?)");
					return -1;
				}
				put += w;
			}
		}
		got += (size_t)r;
	}
	close(fd);
	sha256_final_hex(&ctx, sha_out);
	*len_out = got;
	return 0;
}

static int copy_file_fsync(const char *src, const char *dst)
{
	uint8_t buf[16384];
	int in = open(src, O_RDONLY | O_NOFOLLOW);
	int out;
	ssize_t n;

	if (in < 0)
		return -1;
	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (out < 0) {
		close(in);
		return -1;
	}
	while ((n = read(in, buf, sizeof(buf))) > 0) {
		ssize_t put = 0;
		while (put < n) {
			ssize_t w = write(out, buf + put, (size_t)(n - put));
			if (w <= 0) {
				close(in);
				close(out);
				unlink(dst);
				return -1;
			}
			put += w;
		}
	}
	close(in);
	if (n < 0 || fsync(out) < 0) {
		close(out);
		unlink(dst);
		return -1;
	}
	close(out);
	return 0;
}

static int write_text_fsync(const char *path, const char *text)
{
	size_t len = strlen(text);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);

	if (fd < 0)
		return -1;
	if (write(fd, text, len) != (ssize_t)len || fsync(fd) < 0) {
		close(fd);
		unlink(path);
		return -1;
	}
	close(fd);
	return 0;
}

static void rm_rf_dir(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *de;
	char p[512];

	if (!d)
		return;
	while ((de = readdir(d)) != NULL) {
		struct stat st;
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(p, sizeof(p), "%s/%s", dir, de->d_name) >= (int)sizeof(p))
			continue;
		if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
			rm_rf_dir(p);
		else
			unlink(p);
	}
	closedir(d);
	rmdir(dir);
}

static int mkdir_p_mode(const char *path)
{
	char tmp[256], *p;

	snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			mkdir(tmp, 0700);
			*p = '/';
		}
	}
	return (mkdir(tmp, 0700) == 0 || errno == EEXIST) ? 0 : -1;
}

/* ---- Minimal POSIX ustar reader (for stage2.tar & restore-stock.tar) --- */
static uint64_t parse_octal(const uint8_t *p, size_t n)
{
	uint64_t v = 0;
	size_t i;

	for (i = 0; i < n && p[i] == ' '; i++)
		;
	for (; i < n && p[i] >= '0' && p[i] <= '7'; i++)
		v = (v << 3) | (uint64_t)(p[i] - '0');
	return v;
}

static int is_ustar_archive(const char *path)
{
	uint8_t blk[512];
	int fd = open(path, O_RDONLY | O_NOFOLLOW);
	ssize_t n;

	if (fd < 0)
		return 0;
	n = read(fd, blk, sizeof(blk));
	close(fd);
	return n == 512 && !memcmp(blk + 257, "ustar", 5);
}

static int extract_tar_flat(const char *tar_path, const char *out_dir,
			    int allow_one_subdir, char *err, size_t err_sz)
{
	uint8_t hdr[512], buf[16384];
	int fd = open(tar_path, O_RDONLY | O_NOFOLLOW);
	ssize_t n;

	if (fd < 0) {
		snprintf(err, err_sz, "cannot open tar upload");
		return -1;
	}
	mkdir_p_mode(out_dir);
	while ((n = read(fd, hdr, 512)) == 512) {
		uint64_t sz;
		char name[101], base[101], dst[256];
		char typeflag;
		int out = -1;
		uint64_t rem, pad;

		/* All-zero end-of-archive block */
		{
			int zero = 1, i;
			for (i = 0; i < 512; i++)
				if (hdr[i] != 0) { zero = 0; break; }
			if (zero)
				break;
		}
		memcpy(name, hdr, 100);
		name[100] = '\0';
		typeflag = (char)hdr[156];
		sz = parse_octal(hdr + 124, 12);
		pad = (512 - (sz % 512)) % 512;

		if (strstr(name, "..") || name[0] == '/') {
			close(fd);
			snprintf(err, err_sz, "unsafe path in tar archive");
			return -1;
		}
		if (typeflag == '0' || typeflag == '\0') {
			const char *p = name;
			const char *slash;

			if (!strncmp(p, "./", 2))
				p += 2;
			slash = strchr(p, '/');
			if (slash) {
				if (!allow_one_subdir || strchr(slash + 1, '/') != NULL) {
					close(fd);
					snprintf(err, err_sz, "nested path rejected in tar: %s", name);
					return -1;
				}
				snprintf(base, sizeof(base), "%s", slash + 1);
			} else {
				snprintf(base, sizeof(base), "%s", p);
			}
			if (!base[0] || !strcmp(base, ".") || !strcmp(base, "..")) {
				close(fd);
				snprintf(err, err_sz, "empty filename in tar");
				return -1;
			}
			snprintf(dst, sizeof(dst), "%s/%s", out_dir, base);
			out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
			if (out < 0) {
				close(fd);
				snprintf(err, err_sz, "cannot extract %s", base);
				return -1;
			}
			rem = sz;
			while (rem > 0) {
				size_t want = rem < sizeof(buf) ? (size_t)rem : sizeof(buf);
				ssize_t r = read(fd, buf, want);
				if (r <= 0 || write(out, buf, (size_t)r) != r) {
					close(out);
					close(fd);
					snprintf(err, err_sz, "short read/write extracting %s", base);
					return -1;
				}
				rem -= (uint64_t)r;
			}
			close(out);
		} else if (typeflag == '5') {
			/* directory entry: skip payload if any */
			if (sz > 0 && lseek(fd, (off_t)sz, SEEK_CUR) < 0) {
				close(fd);
				return -1;
			}
		} else {
			close(fd);
			snprintf(err, err_sz, "symlinks/special entries rejected in tar");
			return -1;
		}
		if (pad > 0 && lseek(fd, (off_t)pad, SEEK_CUR) < 0) {
			close(fd);
			return -1;
		}
	}
	close(fd);
	return 0;
}

/* ---- Store staging helpers (POST /flash/stage2, core, dongle) ---------- */
static int stage_stage2_on_store(const struct mtd_part *store_part,
				 const char *uimg_path, char id_out[65],
				 char *err, size_t err_sz)
{
	char blk[32], mnt[64], boot_dir[128], dest_dir[256], dst_img[320], dst_sum[320];
	char act_new[192], act_path[192], manifest[128], khash[65], check_hash[65];
	struct sha256_ctx ctx;
	struct stat st;
	int mounted = 0, rc = -1;

	if (stat(uimg_path, &st) < 0 || sha256_file_hex(uimg_path, khash) < 0) {
		snprintf(err, err_sz, "cannot hash stage-2 kernel");
		return -1;
	}
	snprintf(manifest, sizeof(manifest), "%s  kernel.uImage\n", khash);
	sha256_init(&ctx);
	sha256_update(&ctx, (const uint8_t *)manifest, strlen(manifest));
	sha256_final_hex(&ctx, id_out);

	snprintf(blk, sizeof(blk), "/dev/mtdblock%u", store_part->index);
	snprintf(mnt, sizeof(mnt), "%s/rec-store", TMP_DIR);
	mkdir_p_mode(mnt);
	if (mount(blk, mnt, "jffs2", MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		snprintf(err, err_sz, "cannot mount store %s rw (errno %d)", blk, errno);
		return -1;
	}
	mounted = 1;

	snprintf(boot_dir, sizeof(boot_dir), "%s/kernel6/boot", mnt);
	if (mkdir_p_mode(boot_dir) < 0) {
		snprintf(err, err_sz, "cannot create %s", boot_dir);
		goto out;
	}

	/* If free space is below the new kernel + 256 KiB margin, prune old/corrupt
	 * stage-2 bundles (upload is already verified in RAM before we prune). */
	{
		struct statvfs sv;
		if (statvfs(mnt, &sv) == 0) {
			uint64_t avail = (uint64_t)sv.f_bavail * sv.f_frsize;
			if (avail < (uint64_t)st.st_size + 256U * 1024U) {
				DIR *d = opendir(boot_dir);
				struct dirent *de;
				while (d && (de = readdir(d)) != NULL) {
					char p[512];
					struct stat dst_st;
					if (de->d_name[0] == '.' || !strcmp(de->d_name, id_out) ||
					    !strcmp(de->d_name, "active") || !strcmp(de->d_name, "previous"))
						continue;
					if (snprintf(p, sizeof(p), "%s/%s", boot_dir, de->d_name) >= (int)sizeof(p))
						continue;
					if (lstat(p, &dst_st) == 0 && S_ISDIR(dst_st.st_mode))
						rm_rf_dir(p);
				}
				if (d) closedir(d);
				sync();
			}
		}
	}

	snprintf(dest_dir, sizeof(dest_dir), "%s/%s", boot_dir, id_out);
	snprintf(dst_img, sizeof(dst_img), "%s/kernel.uImage", dest_dir);
	snprintf(dst_sum, sizeof(dst_sum), "%s/SHA256SUMS", dest_dir);
	rm_rf_dir(dest_dir);
	if (mkdir(dest_dir, 0700) < 0) {
		snprintf(err, err_sz, "cannot create stage-2 dir");
		goto out;
	}
	if (copy_file_fsync(uimg_path, dst_img) < 0 ||
	    sha256_file_hex(dst_img, check_hash) < 0 || strcmp(check_hash, khash) != 0) {
		rm_rf_dir(dest_dir);
		snprintf(err, err_sz, "failed writing or verifying stage-2 kernel.uImage on store");
		goto out;
	}
	if (write_text_fsync(dst_sum, manifest) < 0 ||
	    sha256_file_hex(dst_sum, check_hash) < 0 || strcmp(check_hash, id_out) != 0) {
		rm_rf_dir(dest_dir);
		snprintf(err, err_sz, "failed writing or verifying stage-2 SHA256SUMS");
		goto out;
	}

	snprintf(act_new, sizeof(act_new), "%s/active.new", boot_dir);
	snprintf(act_path, sizeof(act_path), "%s/active", boot_dir);
	{
		char id_line[80], readback[80];
		int fd;
		ssize_t r;

		snprintf(id_line, sizeof(id_line), "%s\n", id_out);
		if (write_text_fsync(act_new, id_line) < 0 || rename(act_new, act_path) < 0) {
			snprintf(err, err_sz, "failed updating active boot pointer");
			goto out;
		}
		sync();
		fd = open(act_path, O_RDONLY | O_NOFOLLOW);
		r = fd >= 0 ? read(fd, readback, sizeof(readback) - 1) : -1;
		if (fd >= 0) close(fd);
		if (r <= 0 || strncmp(readback, id_out, 64) != 0) {
			snprintf(err, err_sz, "active pointer readback mismatch");
			goto out;
		}
	}
	rc = 0;

out:
	if (mounted) {
		sync();
		umount2(mnt, 0);
	}
	rmdir(mnt);
	return rc;
}

static int stage_pack_on_store(const struct mtd_part *store_part, const char *pack_name,
			       const char *sqfs_path, const char *pack_id,
			       char *err, size_t err_sz)
{
	char blk[32], mnt[64], packs_dir[128], dest_dir[256], tmp_dst[320], final_dst[320];
	char check_hash[65];
	struct stat st;
	struct statvfs sv;
	int mounted = 0, rc = -1;

	if (stat(sqfs_path, &st) < 0) {
		snprintf(err, err_sz, "cannot stat pack");
		return -1;
	}
	snprintf(blk, sizeof(blk), "/dev/mtdblock%u", store_part->index);
	snprintf(mnt, sizeof(mnt), "%s/rec-store", TMP_DIR);
	mkdir_p_mode(mnt);
	if (mount(blk, mnt, "jffs2", MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		snprintf(err, err_sz, "cannot mount store %s rw", blk);
		return -1;
	}
	mounted = 1;
	snprintf(packs_dir, sizeof(packs_dir), "%s/kernel6/packs", mnt);
	if (mkdir_p_mode(packs_dir) < 0) {
		snprintf(err, err_sz, "cannot create packs dir");
		goto out;
	}

	/* Remove stale packs of the same name if space is needed (new pack is already verified). */
	if (statvfs(mnt, &sv) == 0) {
		uint64_t avail_kib = ((uint64_t)sv.f_bavail * sv.f_frsize) / 1024U;
		uint64_t need_kib = ((uint64_t)st.st_size + 1023U) / 1024U;
		if (avail_kib <= need_kib + CACHE_FLOOR_KIB) {
			DIR *d = opendir(packs_dir);
			struct dirent *de;
			while (d && (de = readdir(d)) != NULL) {
				char oldf[640], oldd[512];
				if (de->d_name[0] == '.' || !strcmp(de->d_name, pack_id))
					continue;
				if (snprintf(oldd, sizeof(oldd), "%s/%s", packs_dir, de->d_name) >= (int)sizeof(oldd))
					continue;
				if (snprintf(oldf, sizeof(oldf), "%s/%s.sqfs", oldd, pack_name) >= (int)sizeof(oldf))
					continue;
				if (unlink(oldf) == 0)
					rmdir(oldd);
			}
			if (d) closedir(d);
			sync();
		}
		if (statvfs(mnt, &sv) == 0) {
			avail_kib = ((uint64_t)sv.f_bavail * sv.f_frsize) / 1024U;
			if (avail_kib <= need_kib + CACHE_FLOOR_KIB) {
				snprintf(err, err_sz, "insufficient space on store (%llu KiB free, need %llu + %u KiB floor)",
					 (unsigned long long)avail_kib, (unsigned long long)need_kib, CACHE_FLOOR_KIB);
				goto out;
			}
		}
	}

	snprintf(dest_dir, sizeof(dest_dir), "%s/%s", packs_dir, pack_id);
	mkdir(dest_dir, 0700);
	snprintf(tmp_dst, sizeof(tmp_dst), "%s/.%s.sqfs.new", dest_dir, pack_name);
	snprintf(final_dst, sizeof(final_dst), "%s/%s.sqfs", dest_dir, pack_name);
	if (copy_file_fsync(sqfs_path, tmp_dst) < 0 ||
	    sha256_file_hex(tmp_dst, check_hash) < 0 || strcmp(check_hash, pack_id) != 0) {
		unlink(tmp_dst);
		snprintf(err, err_sz, "copied pack failed verification");
		goto out;
	}
	if (rename(tmp_dst, final_dst) < 0) {
		unlink(tmp_dst);
		snprintf(err, err_sz, "failed publishing pack");
		goto out;
	}
	sync();
	if (sha256_file_hex(final_dst, check_hash) < 0 || strcmp(check_hash, pack_id) != 0) {
		snprintf(err, err_sz, "published pack readback mismatch");
		goto out;
	}
	rc = 0;

out:
	if (mounted) {
		sync();
		umount2(mnt, 0);
	}
	rmdir(mnt);
	return rc;
}

/* ---- Cross-partition stock restore helper ------------------------------ */
/* Write a byte slice of the 16 MiB stock NOR image [stock_off, stock_off + len)
 * across the live Layout R partitions (mtd1..mtd5), using mtdflash write-range
 * on exact 64 KiB eraseblock boundaries. Never touches u-boot (mtd0) or mfg (mtd6). */
static int write_stock_span(const struct mtd_part *parts, int nparts,
			    uint32_t stock_off, const uint8_t *data, uint32_t len,
			    char *err, size_t err_sz)
{
	uint32_t cur = stock_off;
	uint32_t end = stock_off + len;
	int i;

	if ((stock_off % BLOCK_SZ) != 0 || (len % BLOCK_SZ) != 0 ||
	    stock_off < 0x010000U || end > 0xFF0000U) {
		snprintf(err, err_sz, "stock restore span out of writable NOR bounds");
		return -1;
	}
	for (i = 0; i < nparts && cur < end; i++) {
		uint32_t p_start = parts[i].offset;
		uint32_t p_end = parts[i].offset + parts[i].size;
		uint32_t ov_start, ov_end, ov_len, rel_off;
		char slice_path[128], hex_off[16], hex_len[16];
		char *argv[7];
		int fd;

		if (p_end <= cur || p_start >= end)
			continue;
		if (!strcmp(parts[i].label, "u-boot") || !strcmp(parts[i].label, "mfg")) {
			snprintf(err, err_sz, "refusing to touch protected partition %s", parts[i].label);
			return -1;
		}
		ov_start = cur > p_start ? cur : p_start;
		ov_end = end < p_end ? end : p_end;
		ov_len = ov_end - ov_start;
		rel_off = ov_start - p_start;

		snprintf(slice_path, sizeof(slice_path), "%s/restore-slice.bin", TMP_DIR);
		fd = open(slice_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
		if (fd < 0) {
			snprintf(err, err_sz, "cannot create restore slice");
			return -1;
		}
		{
			const uint8_t *src = data + (ov_start - stock_off);
			uint32_t put = 0;
			while (put < ov_len) {
				ssize_t w = write(fd, src + put, ov_len - put);
				if (w <= 0) {
					close(fd);
					unlink(slice_path);
					snprintf(err, err_sz, "write restore slice failed");
					return -1;
				}
				put += (uint32_t)w;
			}
		}
		close(fd);

		snprintf(hex_off, sizeof(hex_off), "%x", rel_off);
		snprintf(hex_len, sizeof(hex_len), "%x", ov_len);
		argv[0] = (char *)MTDFLASH_BIN;
		argv[1] = "write-range";
		argv[2] = (char *)parts[i].label;
		argv[3] = hex_off;
		argv[4] = hex_len;
		argv[5] = slice_path;
		argv[6] = NULL;
		if (run_mtdflash(argv, err, err_sz) < 0) {
			unlink(slice_path);
			return -1;
		}
		unlink(slice_path);
		cur = ov_end;
	}
	if (cur != end) {
		snprintf(err, err_sz, "incomplete partition coverage during stock restore");
		return -1;
	}
	return 0;
}

/* ---- Endpoint handlers ------------------------------------------------- */
static void handle_status(const struct mtd_part *parts, int nparts)
{
	char ssh_state[64] = "disabled_no_keys:none", *colon;
	const char *ssh_status = "disabled_no_keys", *ssh_src = "none";
	int is_layout_r = find_part(parts, nparts, "recovery", NULL) != NULL;
	FILE *f = fopen(SSH_STATE_PATH, "r");
	int i;

	if (f) {
		if (fgets(ssh_state, sizeof(ssh_state), f)) {
			size_t l = strlen(ssh_state);
			while (l > 0 && (ssh_state[l-1] == '\n' || ssh_state[l-1] == '\r'))
				ssh_state[--l] = '\0';
			colon = strchr(ssh_state, ':');
			if (colon) {
				*colon = '\0';
				ssh_status = ssh_state;
				ssh_src = colon + 1;
			}
		}
		fclose(f);
	}

	printf("Status: 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n\r\n");
	printf("{\"ok\":true,\"mode\":\"recovery\",\"layout\":\"%s\",\"ip\":\"192.168.76.1\","
	       "\"ssh\":\"%s\",\"ssh_key_source\":\"%s\",\"partitions\":[",
	       is_layout_r ? "layout-r" : "stock", ssh_status, ssh_src);
	for (i = 0; i < nparts; i++) {
		printf("%s{\"mtd\":\"mtd%u\",\"label\":\"%s\",\"offset\":\"0x%06x\","
		       "\"size\":%u,\"writable\":%s}",
		       i ? "," : "", parts[i].index, parts[i].label,
		       parts[i].offset, parts[i].size,
		       parts[i].writable ? "true" : "false");
	}
	printf("]}\n");
	fflush(stdout);
}

static void handle_flash(const struct mtd_part *parts, int nparts, const char *target)
{
	char exp_sha[65] = "", got_sha[65] = "", err[256] = "", ih_name[40] = "";
	char up_path[128], json[512];
	const struct mtd_part *p = NULL;
	size_t max_bytes = 0, up_len = 0;
	int have_sha, is_erase = 0;
	char qval[16];

	if (!strcmp(target, "u-boot") || !strcmp(target, "mtd0") ||
	    !strcmp(target, "mfg") || !strcmp(target, "mtd6")) {
		send_err(403, "Forbidden", "partition is read-only protected (u-boot/mfg)");
		return;
	}

	have_sha = get_expected_sha256(exp_sha);
	if (have_sha < 0) {
		send_err(400, "Bad Request", "invalid X-Sha256 / sha256 parameter (must be 64 hex chars)");
		return;
	}
	if (query_param(getenv("QUERY_STRING"), "erase", qval, sizeof(qval)) == 0 && !strcmp(qval, "1"))
		is_erase = 1;

	/* Resolve target partition and strict size cap. */
	if (!strcmp(target, "loader") || !strcmp(target, "kernel") || !strcmp(target, "mtd1")) {
		p = find_part(parts, nparts, "loader", "kernel");
		max_bytes = p ? p->size : 0;
	} else if (!strcmp(target, "recovery") || !strcmp(target, "kernel2") || !strcmp(target, "mtd2")) {
		p = find_part(parts, nparts, "recovery", "kernel2");
		max_bytes = p ? p->size : 0;
	} else if (!strcmp(target, "root") || !strcmp(target, "mtd3")) {
		p = find_part(parts, nparts, "root", NULL);
		max_bytes = p ? p->size : 0;
	} else if (!strcmp(target, "stage2") || !strcmp(target, "core") || !strcmp(target, "dongle")) {
		p = find_part(parts, nparts, "store", "cache");
		max_bytes = p && p->size > 512U * 1024U ? p->size - 512U * 1024U : 0;
	} else if (!strcmp(target, "data") || !strcmp(target, "mtd4")) {
		p = find_part(parts, nparts, "data", NULL);
		max_bytes = p ? p->size : 0;
	} else if (!strcmp(target, "store") || !strcmp(target, "cache") || !strcmp(target, "mtd5")) {
		p = find_part(parts, nparts, "store", "cache");
		max_bytes = p ? p->size : 0;
	} else {
		send_err(400, "Bad Request", "unknown flash target");
		return;
	}

	if (!p || max_bytes == 0) {
		send_err(404, "Not Found", "target MTD partition not found");
		return;
	}
	if (!p->writable) {
		send_err(403, "Forbidden", "target MTD partition is read-only");
		return;
	}

	/* Clean erase shortcut for data/store */
	if (is_erase && (!strcmp(target, "data") || !strcmp(target, "mtd4") ||
			 !strcmp(target, "store") || !strcmp(target, "cache") || !strcmp(target, "mtd5"))) {
		char *argv[] = { (char *)MTDFLASH_BIN, "erase", (char *)p->label, NULL };
		if (run_mtdflash(argv, err, sizeof(err)) < 0) {
			send_err(500, "Internal Server Error", err);
			return;
		}
		snprintf(json, sizeof(json), "{\"ok\":true,\"partition\":\"%s\",\"action\":\"erased\"}", p->label);
		send_json(200, "OK", json);
		return;
	}

	snprintf(up_path, sizeof(up_path), "%s/recovery-upload.bin", TMP_DIR);
	if (read_upload_body(up_path, max_bytes, &up_len, got_sha, err, sizeof(err)) < 0) {
		send_err(400, "Bad Request", err);
		return;
	}
	if (have_sha == 1 && strcmp(got_sha, exp_sha) != 0) {
		unlink(up_path);
		send_err(400, "Bad Request", "SHA-256 mismatch");
		return;
	}

	/* Per-partition verification & write */
	if (!strcmp(target, "loader") || !strcmp(target, "kernel") || !strcmp(target, "mtd1")) {
		char *argv[] = { (char *)MTDFLASH_BIN, "write", (char *)p->label, up_path, NULL };
		if (verify_uimage_file(up_path, p->size, "loader", "recovery", "k6s2",
				       ih_name, sizeof(ih_name), err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(400, "Bad Request", err);
			return;
		}
		if (run_mtdflash(argv, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(500, "Internal Server Error", err);
			return;
		}
	} else if (!strcmp(target, "recovery") || !strcmp(target, "kernel2") || !strcmp(target, "mtd2")) {
		char *argv[] = { (char *)MTDFLASH_BIN, "write", (char *)p->label, up_path, NULL };
		if (verify_uimage_file(up_path, p->size, "recovery", "loader", NULL,
				       ih_name, sizeof(ih_name), err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(400, "Bad Request", err);
			return;
		}
		if (run_mtdflash(argv, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(500, "Internal Server Error", err);
			return;
		}
	} else if (!strcmp(target, "root") || !strcmp(target, "mtd3")) {
		char *argv[] = { (char *)MTDFLASH_BIN, "write", (char *)p->label, up_path, NULL };
		if (have_sha != 1) {
			unlink(up_path);
			send_err(400, "Bad Request", "SHA-256 (X-Sha256 or ?sha256=) required for SquashFS root");
			return;
		}
		if (verify_squashfs_file(up_path, p->size, 1, 1, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(400, "Bad Request", err);
			return;
		}
		if (run_mtdflash(argv, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(500, "Internal Server Error", err);
			return;
		}
	} else if (!strcmp(target, "stage2")) {
		char uimg_use[256], tar_dir[128], stage2_id[65] = "";
		int is_tar = is_ustar_archive(up_path);

		if (is_tar) {
			char sum_path[256], line[128], want_hash[65], got_khash[65];
			FILE *sf;

			snprintf(tar_dir, sizeof(tar_dir), "%s/rec-stage2-tar", TMP_DIR);
			rm_rf_dir(tar_dir);
			if (extract_tar_flat(up_path, tar_dir, 1, err, sizeof(err)) < 0) {
				rm_rf_dir(tar_dir);
				unlink(up_path);
				send_err(400, "Bad Request", err);
				return;
			}
			snprintf(uimg_use, sizeof(uimg_use), "%s/kernel.uImage", tar_dir);
			snprintf(sum_path, sizeof(sum_path), "%s/SHA256SUMS", tar_dir);
			sf = fopen(sum_path, "r");
			if (!sf || !fgets(line, sizeof(line), sf) ||
			    strlen(line) < 66 || line[64] != ' ' || line[65] != ' ' ||
			    strncmp(line + 66, "kernel.uImage", 13) != 0) {
				if (sf) fclose(sf);
				rm_rf_dir(tar_dir);
				unlink(up_path);
				send_err(400, "Bad Request", "invalid stage-2 tar bundle (bad SHA256SUMS)");
				return;
			}
			fclose(sf);
			memcpy(want_hash, line, 64);
			want_hash[64] = '\0';
			if (sha256_file_hex(uimg_use, got_khash) < 0 || strcmp(want_hash, got_khash) != 0) {
				rm_rf_dir(tar_dir);
				unlink(up_path);
				send_err(400, "Bad Request", "stage-2 tar kernel.uImage SHA-256 mismatch");
				return;
			}
		} else {
			snprintf(uimg_use, sizeof(uimg_use), "%s", up_path);
		}
		if (verify_uimage_file(uimg_use, max_bytes, NULL, "loader", "recovery",
				       ih_name, sizeof(ih_name), err, sizeof(err)) < 0) {
			if (is_tar) rm_rf_dir(tar_dir);
			unlink(up_path);
			send_err(400, "Bad Request", err);
			return;
		}
		if (stage_stage2_on_store(p, uimg_use, stage2_id, err, sizeof(err)) < 0) {
			if (is_tar) rm_rf_dir(tar_dir);
			unlink(up_path);
			send_err(500, "Internal Server Error", err);
			return;
		}
		if (is_tar) rm_rf_dir(tar_dir);
		unlink(up_path);
		snprintf(json, sizeof(json),
			 "{\"ok\":true,\"partition\":\"stage2\",\"id\":\"%s\",\"bytes\":%lu,\"sha256\":\"%s\"}",
			 stage2_id, (unsigned long)up_len, got_sha);
		send_json(200, "OK", json);
		return;
	} else if (!strcmp(target, "core") || !strcmp(target, "dongle")) {
		if (have_sha != 1) {
			unlink(up_path);
			send_err(400, "Bad Request", "SHA-256 (X-Sha256 or ?sha256=) required for SquashFS pack");
			return;
		}
		if (verify_squashfs_file(up_path, max_bytes, 0, 1, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(400, "Bad Request", err);
			return;
		}
		if (stage_pack_on_store(p, target, up_path, got_sha, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(500, "Internal Server Error", err);
			return;
		}
	} else {
		/* data or store raw JFFS2 image */
		char *argv[] = { (char *)MTDFLASH_BIN, "write", (char *)p->label, up_path, NULL };
		if (have_sha != 1) {
			unlink(up_path);
			send_err(400, "Bad Request", "SHA-256 (X-Sha256 or ?sha256=) required for JFFS2 flash");
			return;
		}
		if (verify_jffs2_file(up_path, p->size, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(400, "Bad Request", err);
			return;
		}
		if (run_mtdflash(argv, err, sizeof(err)) < 0) {
			unlink(up_path);
			send_err(500, "Internal Server Error", err);
			return;
		}
	}

	unlink(up_path);
	snprintf(json, sizeof(json),
		 "{\"ok\":true,\"partition\":\"%s\",\"bytes\":%lu,\"sha256\":\"%s\"}",
		 target, (unsigned long)up_len, got_sha);
	send_json(200, "OK", json);
}

static int load_padded_bin(const char *path, uint8_t *dst, uint32_t max_len)
{
	int fd = open(path, O_RDONLY | O_NOFOLLOW);
	size_t got = 0;
	ssize_t r;

	memset(dst, 0xff, max_len);
	if (fd < 0)
		return -1;
	while (got < max_len) {
		r = read(fd, dst + got, max_len - got);
		if (r <= 0)
			break;
		got += (size_t)r;
	}
	close(fd);
	return got > 0 ? 0 : -1;
}

static void handle_restore_stock(const struct mtd_part *parts, int nparts)
{
	char exp_sha[65] = "", got_sha[65] = "", err[256] = "";
	char up_path[128], ext_dir[128], p1[192], p2[192], p3[192], p4[192], p5[192];
	const struct mtd_part *p_loader = find_part(parts, nparts, "loader", "kernel");
	size_t up_len = 0;
	struct stat st;
	uint8_t *stock_buf = NULL;
	int have_sha = get_expected_sha256(exp_sha);
	int has4, has5;

	if (have_sha != 1) {
		send_err(400, "Bad Request", "X-Sha256 or ?sha256= is required for /restore-stock");
		return;
	}
	if (!p_loader || !p_loader->writable) {
		send_err(500, "Internal Server Error", "loader/kernel MTD partition unavailable");
		return;
	}

	snprintf(up_path, sizeof(up_path), "%s/recovery-stock.tar", TMP_DIR);
	snprintf(ext_dir, sizeof(ext_dir), "%s/recovery-stock", TMP_DIR);
	if (read_upload_body(up_path, 16U * 1024U * 1024U, &up_len, got_sha, err, sizeof(err)) < 0) {
		send_err(400, "Bad Request", err);
		return;
	}
	if (strcmp(got_sha, exp_sha) != 0) {
		unlink(up_path);
		send_err(400, "Bad Request", "stock backup tar SHA-256 mismatch");
		return;
	}
	if (!is_ustar_archive(up_path)) {
		unlink(up_path);
		send_err(400, "Bad Request", "restore-stock expects a ustar tar archive (mtd1.bin, mtd2.bin, mtd3.bin[, mtd4.bin, mtd5.bin])");
		return;
	}
	rm_rf_dir(ext_dir);
	if (extract_tar_flat(up_path, ext_dir, 1, err, sizeof(err)) < 0) {
		rm_rf_dir(ext_dir);
		unlink(up_path);
		send_err(400, "Bad Request", err);
		return;
	}
	unlink(up_path);

	snprintf(p1, sizeof(p1), "%s/mtd1.bin", ext_dir);
	snprintf(p2, sizeof(p2), "%s/mtd2.bin", ext_dir);
	snprintf(p3, sizeof(p3), "%s/mtd3.bin", ext_dir);
	snprintf(p4, sizeof(p4), "%s/mtd4.bin", ext_dir);
	snprintf(p5, sizeof(p5), "%s/mtd5.bin", ext_dir);
	has4 = (stat(p4, &st) == 0);
	has5 = (stat(p5, &st) == 0);

	/* Verify ALL stock images BEFORE modifying a single eraseblock on flash. */
	if (verify_uimage_file(p1, 0x0F0000U, NULL, "recovery", NULL, NULL, 0, err, sizeof(err)) < 0 ||
	    verify_uimage_file(p2, 0x0F0000U, NULL, "recovery", NULL, NULL, 0, err, sizeof(err)) < 0 ||
	    verify_squashfs_file(p3, 0x400000U, 1, 0, err, sizeof(err)) < 0 ||
	    (has4 && verify_jffs2_file(p4, 0x500000U, err, sizeof(err)) < 0) ||
	    (has5 && verify_jffs2_file(p5, 0x500000U, err, sizeof(err)) < 0)) {
		rm_rf_dir(ext_dir);
		send_err(400, "Bad Request", err);
		return;
	}

	/* Assemble contiguous stock 0x100000..0xff0000 (15,296 KiB) in RAM, padded 0xFF. */
	stock_buf = malloc(0xEF0000U);
	if (!stock_buf) {
		rm_rf_dir(ext_dir);
		send_err(500, "Internal Server Error", "out of memory assembling stock NOR image");
		return;
	}
	memset(stock_buf, 0xff, 0xEF0000U);
	if (load_padded_bin(p2, stock_buf + 0x000000U, 0x0F0000U) < 0 ||
	    load_padded_bin(p3, stock_buf + 0x0F0000U, 0x400000U) < 0 ||
	    (has4 && load_padded_bin(p4, stock_buf + 0x4F0000U, 0x500000U) < 0) ||
	    (has5 && load_padded_bin(p5, stock_buf + 0x9F0000U, 0x500000U) < 0)) {
		free(stock_buf);
		rm_rf_dir(ext_dir);
		send_err(500, "Internal Server Error", "failed loading extracted stock images");
		return;
	}

	/* Safe write ordering:
	 *   1. Write 0x2b0000..0xff0000 first (Layout R mtd2 recovery still intact!).
	 *   2. Write 0x100000..0x2b0000 (stock mtd2 + mtd3 head, header-last on Layout R mtd2).
	 *   3. Write stock mtd1 (0x010000..0x100000, header-last via mtdflash) LAST. */
	if (write_stock_span(parts, nparts, 0x2B0000U, stock_buf + 0x1B0000U, 0xD40000U, err, sizeof(err)) < 0 ||
	    write_stock_span(parts, nparts, 0x100000U, stock_buf + 0x000000U, 0x1B0000U, err, sizeof(err)) < 0) {
		free(stock_buf);
		rm_rf_dir(ext_dir);
		send_err(500, "Internal Server Error", err);
		return;
	}
	free(stock_buf);
	{
		char *argv[] = { (char *)MTDFLASH_BIN, "write", (char *)p_loader->label, p1, NULL };
		if (run_mtdflash(argv, err, sizeof(err)) < 0) {
			rm_rf_dir(ext_dir);
			send_err(500, "Internal Server Error", err);
			return;
		}
	}
	rm_rf_dir(ext_dir);
	send_json(200, "OK", "{\"ok\":true,\"action\":\"stock_restored\"}");
}

static void handle_reboot(void)
{
	sync();
	send_json(200, "OK", "{\"ok\":true,\"action\":\"rebooting\"}");
#ifndef K6_RECOVERY_API_HOST_TEST
	{
		pid_t pid = fork();
		if (pid == 0) {
			close(0);
			close(1);
			close(2);
			sleep(1);
			sync();
			reboot(RB_AUTOBOOT);
			_exit(0);
		}
	}
#endif
}

static int recovery_api_dispatch(void)
{
	const char *method = getenv("REQUEST_METHOD");
	const char *path = getenv("PATH_INFO");
	struct mtd_part parts[16];
	int nparts, lock_fd = -1;

	if (!method) method = "GET";
	if (!path) path = "";

	nparts = load_mtd_table(parts, 16);

	if (!strcmp(method, "GET") && (!strcmp(path, "/status") || !strcmp(path, "status"))) {
		handle_status(parts, nparts);
		return 0;
	}

	if (!strcmp(method, "POST")) {
		char lock_path[96];
		snprintf(lock_path, sizeof(lock_path), "%s/recovery-flash.lock", TMP_DIR);
		lock_fd = open(lock_path, O_RDWR | O_CREAT, 0600);
		if (lock_fd >= 0 && flock(lock_fd, LOCK_EX | LOCK_NB) < 0) {
			close(lock_fd);
			send_err(409, "Conflict", "another flash operation is already in progress");
			return 0;
		}
		if (!strncmp(path, "/flash/", 7) && path[7] != '\0' && !strchr(path + 7, '/')) {
			handle_flash(parts, nparts, path + 7);
		} else if (!strcmp(path, "/restore-stock")) {
			handle_restore_stock(parts, nparts);
		} else if (!strcmp(path, "/reboot")) {
			handle_reboot();
		} else {
			send_err(404, "Not Found", "unknown API endpoint");
		}
		if (lock_fd >= 0)
			close(lock_fd);
		return 0;
	}

	send_err(405, "Method Not Allowed", "method not allowed");
	return 0;
}

#ifndef K6_RECOVERY_API_HOST_TEST
int main(void)
{
	return recovery_api_dispatch();
}
#endif
