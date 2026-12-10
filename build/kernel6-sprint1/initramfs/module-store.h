/* SPDX-License-Identifier: GPL-2.0 */
/* Hash implementation from the pinned BSD-licensed wpa_supplicant source. */
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#include "sha256_i.h"

#define CACHE_ROOT "/mnt/k6-store"
#define CACHE_SET CACHE_ROOT "/kernel6/sets/" MODULE_SET_ID
#define RECOVERY_SET "/rescue"
#define RAM_SUPPLICANT "/ram/wpa_supplicant"
#define SHA256_HEX 64
#ifndef __NR_finit_module
#define __NR_finit_module 4348	/* MIPS O32 */
#endif

static int hash_matches(struct sha256_state *state, const char *expected)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char digest[SHA256_HEX / 2];
	size_t i;

	if (sha256_done(state, digest))
		return 0;
	for (i = 0; i < sizeof(digest); i++)
		if (expected[2 * i] != hex[digest[i] >> 4] ||
		    expected[2 * i + 1] != hex[digest[i] & 15])
			return 0;
	return 1;
}

static int verify_file(const char *name, const char *hash)
{
	static unsigned char buffer[16384];
	struct sha256_state state;
	char path[sizeof(CACHE_SET) + 64];
	int fd, size;

	snprintf(path, sizeof(path), CACHE_SET "/%s", name);
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return -1;
	sha256_init(&state);
	while ((size = read(fd, buffer, sizeof(buffer))) > 0) {
		if (sha256_process(&state, buffer, size) < 0) {
			size = -1;
			break;
		}
	}
	close(fd);
	return size == 0 && hash_matches(&state, hash) ? 0 : -1;
}

static int load_one_module(const char *directory, const char *name)
{
	char path[sizeof(CACHE_SET) + 64], message[96];
	int fd, ok = 0;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0 || my_syscall3(__NR_finit_module, fd, "", 0) < 0) {
		snprintf(message, sizeof(message), "module %s failed", name);
		log_message(message);
	} else {
		ok = 1;
	}
	if (fd >= 0)
		close(fd);
	return ok;
}

static int load_checked_set(void)
{
	static char manifest[8192];
	struct sha256_state state;
	char *line, *end, *name, message[128];
	int fd, size, length, modules = 0;

	fd = open(CACHE_SET "/SHA256SUMS", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return -1;
	size = read(fd, manifest, sizeof(manifest));
	close(fd);
	if (size <= 0 || size == (int)sizeof(manifest))
		return -1;
	manifest[size] = 0;
	sha256_init(&state);
	if (sha256_process(&state, (const unsigned char *)manifest, size) ||
	    !hash_matches(&state, MODULE_SET_ID))
		return -1;

	/* Authenticate every file before the first finit_module. A damaged late
	 * dependency must not leave a mixture of cache and recovery modules. */
	for (line = manifest; *line; line = end + 1) {
		end = strchr(line, '\n');
		if (!end || end - line <= SHA256_HEX + 2 ||
		    line[SHA256_HEX] != ' ' || line[SHA256_HEX + 1] != ' ')
			return -1;
		name = line + SHA256_HEX + 2;
		if (end - name >= 64)
			return -1;
		*end = 0;
		if (strchr(name, '/') || verify_file(name, line) < 0) {
			snprintf(message, sizeof(message), "invalid module store file: %s", name);
			log_message(message);
			return -1;
		}
		*end = '\n';
	}
	if (copy_resource(CACHE_SET "/wpa_supplicant", RAM_SUPPLICANT, 0755) < 0)
		return -1;
	for (line = manifest; *line; line = end + 1) {
		name = line + SHA256_HEX + 2;
		end = strchr(name, '\n');
		*end = 0;
		length = end - name;
		if (length > 3 && !strcmp(end - 3, ".ko")) {
			/* Sprint 2 (A2): the serial gadget is recovery-only. It stays in
			 * the verified set, but a normal boot loads gadgetfs instead so
			 * stock usbhid owns the port as 046d:c129. */
			if (!strcmp(name, "g_serial.ko") || !strcmp(name, "u_serial.ko") ||
			    !strcmp(name, "usb_f_acm.ko") || !strcmp(name, "usb_f_obex.ko") ||
			    !strcmp(name, "usb_f_serial.ko"))
				continue;
			load_one_module(CACHE_SET, name);
			modules++;
		}
	}
	snprintf(message, sizeof(message), "module store %s verified on mtd5 (%d modules)", MODULE_SET_ID, modules);
	log_message(message);
	return 0;
}

static int load_module_store(void)
{
	int status;

	/* No stock process sees this mount. Never remount it writable here. */
	if (mount("/dev/mtdblock5", CACHE_ROOT, "jffs2",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		log_message("cannot mount module store on mtd5 read-only");
		return -1;
	}
	status = load_checked_set();
	if (umount2(CACHE_ROOT, 0) < 0)
		log_message("could not unmount the read-only module store");
	if (status < 0)
		log_message("refused module store: missing, damaged or mismatched set " MODULE_SET_ID);
	return status;
}

static void load_embedded_recovery(void)
{
	char list[1024], message[96], *line, *end;
	int fd, size, listed = 0, loaded = 0;

	log_message("using embedded Wi-Fi recovery; stock init will not run");
	fd = open(RECOVERY_SET "/load.list", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	size = read(fd, list, sizeof(list) - 1);
	close(fd);
	if (size <= 0)
		return;
	list[size] = 0;
	for (line = list; (end = strchr(line, '\n')); line = end + 1) {
		*end = 0;
		listed++;
		loaded += load_one_module(RECOVERY_SET, line);
	}
	/* These modules are inside the uImage's initramfs; neither mtd4 nor mtd5 supplies them. */
	snprintf(message, sizeof(message), "embedded recovery: %d of %d modules loaded from " RECOVERY_SET,
		 loaded, listed);
	log_message(message);
	/* The image carries no supplicant (Sprint 2): borrow the userspace binary from
	 * any staged set on mtd5. It has no vermagic; the nl80211 ABI it speaks to the
	 * embedded rescue modules is stable across these builds. */
	if (mount("/dev/mtdblock5", CACHE_ROOT, "jffs2",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) == 0) {
		DIR *sets = opendir(CACHE_ROOT "/kernel6/sets");
		struct dirent entry, *result;

		while (sets && !readdir_r(sets, &entry, &result) && result) {
			char path[sizeof(CACHE_ROOT) + 96];

			if (entry.d_name[0] == '.')
				continue;
			snprintf(path, sizeof(path), CACHE_ROOT "/kernel6/sets/%s/wpa_supplicant",
				 entry.d_name);
			/* A damaged set's file copies fine but cannot run; only borrow
			 * a file that is at least an ELF image, and keep looking. */
			{
				char magic[4];
				int fd = open(path, O_RDONLY | O_CLOEXEC);

				if (fd < 0 || read(fd, magic, sizeof(magic)) != (int)sizeof(magic) ||
				    magic[0] != 0x7f || magic[1] != 'E' || magic[2] != 'L' ||
				    magic[3] != 'F') {
					if (fd >= 0)
						close(fd);
					continue;
				}
				close(fd);
			}
			if (copy_resource(path, RAM_SUPPLICANT, 0755) == 0) {
				log_message("recovery: WPA2 supplicant borrowed from a staged set on mtd5");
				break;
			}
		}
		if (sets)
			closedir(sets);
		if (umount2(CACHE_ROOT, 0) < 0)
			log_message("recovery: could not unmount the module store");
	}
	if (access(RAM_SUPPLICANT, X_OK) < 0)
		log_message("recovery: no WPA2 supplicant available (mtd5 has no staged set)");
}
