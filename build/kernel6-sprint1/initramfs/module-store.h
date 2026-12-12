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

/* Read-only SquashFS-xz packs (REVIEW_FLASH_STORAGE_LAYOUT.md §3C / Option 1). A pack is a
 * file on mtd5's JFFS2 next to the stage-2 uImage; its ID is the SHA-256 of the pack file
 * itself and is compiled into this image exactly like MODULE_SET_ID. Nothing in a pack is
 * mounted, let alone loaded, before the file's SHA-256 matches that ID. A build without
 * packs leaves CORE_PACK_ID empty and /init uses the extracted set as before. */
#ifndef CORE_PACK_ID
#define CORE_PACK_ID ""
#endif
#define PACK_DIR CACHE_ROOT "/kernel6/packs/" CORE_PACK_ID
#define PACK_FILE PACK_DIR "/core.sqfs"
#define PACK_MNT "/mnt/k6-pack"
/* linux/loop.h values (stable uapi); the toolchain sysroot has no loop.h. */
#define K6_LOOP_SET_FD 0x4C00
#define K6_LOOP_CLR_FD 0x4C01
#define K6_LOOP_CTL_GET_FREE 0x4C82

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

/* hash_file PATH: SHA-256 of a regular file, compared with EXPECTED. O_NOFOLLOW and
 * O_NONBLOCK keep a symlink or a FIFO at that path from being followed or blocking. */
static int hash_file(const char *path, const char *expected)
{
	static unsigned char buffer[16384];
	struct sha256_state state;
	int fd, size;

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
	return size == 0 && hash_matches(&state, expected) ? 0 : -1;
}

static int verify_file(const char *directory, const char *name, const char *hash)
{
	char path[sizeof(CACHE_SET) + 64];

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	return hash_file(path, hash);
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

/* Authenticate the set in DIRECTORY: its manifest must hash to MODULE_SET_ID and every
 * file it names must match, before the first finit_module. A damaged late dependency must
 * not leave a mixture of store and recovery modules. */
static int load_checked_set(const char *directory)
{
	static char manifest[8192];
	struct sha256_state state;
	char path[sizeof(CACHE_SET) + 64], *line, *end, *name, message[128];
	int fd, size, length, modules = 0;

	snprintf(path, sizeof(path), "%s/SHA256SUMS", directory);
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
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

	for (line = manifest; *line; line = end + 1) {
		end = strchr(line, '\n');
		if (!end || end - line <= SHA256_HEX + 2 ||
		    line[SHA256_HEX] != ' ' || line[SHA256_HEX + 1] != ' ')
			return -1;
		name = line + SHA256_HEX + 2;
		if (end - name >= 64)
			return -1;
		*end = 0;
		if (strchr(name, '/') || verify_file(directory, name, line) < 0) {
			snprintf(message, sizeof(message), "invalid module store file: %s", name);
			log_message(message);
			return -1;
		}
		*end = '\n';
	}
	snprintf(path, sizeof(path), "%s/wpa_supplicant", directory);
	if (copy_resource(path, RAM_SUPPLICANT, 0755) < 0)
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
			load_one_module(directory, name);
			modules++;
		}
	}
	snprintf(message, sizeof(message), "module store %s verified on mtd5 (%d modules)", MODULE_SET_ID, modules);
	log_message(message);
	return 0;
}

/* Attach PATH to a free loop device and mount it read-only at TARGET as squashfs. On
 * success the loop device name is written to LOOPDEV (16 bytes) for loop_release(). */
static int loop_mount_pack(const char *path, const char *target, char *loopdev)
{
	int ctl, file, loop, index;

	ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
	if (ctl < 0)
		return -1;
	index = ioctl(ctl, K6_LOOP_CTL_GET_FREE, 0);
	close(ctl);
	if (index < 0)
		return -1;
	snprintf(loopdev, 16, "/dev/loop%d", index);
	file = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (file < 0)
		return -1;
	loop = open(loopdev, O_RDONLY | O_CLOEXEC);
	if (loop < 0 || ioctl(loop, K6_LOOP_SET_FD, file) < 0) {
		if (loop >= 0)
			close(loop);
		close(file);
		return -1;
	}
	close(file);	/* the loop device holds its own reference to the file */
	if (mount(loopdev, target, "squashfs",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		ioctl(loop, K6_LOOP_CLR_FD, 0);
		close(loop);
		return -1;
	}
	close(loop);
	return 0;
}

static void loop_release(const char *loopdev)
{
	int loop = open(loopdev, O_RDONLY | O_CLOEXEC);

	if (loop >= 0) {
		ioctl(loop, K6_LOOP_CLR_FD, 0);
		close(loop);
	}
}

/* Mount the core pack read-only by loop, after its SHA-256 matched the ID compiled into
 * this image. The store is mtd5 (already mounted read-only at CACHE_ROOT). Returns 0 when
 * the pack is mounted; LOOPDEV then names the loop device to release. */
static int pack_mount(char *loopdev)
{
	if (!CORE_PACK_ID[0])
		return -1;
	if (hash_file(PACK_FILE, CORE_PACK_ID) < 0) {
		log_message("no core pack with this build's ID on mtd5 (missing, damaged or from another build)");
		return -1;
	}
	if (mkdir(PACK_MNT, 0700) < 0 && errno != EEXIST)
		return -1;
	if (loop_mount_pack(PACK_FILE, PACK_MNT, loopdev) < 0) {
		log_message("core pack verified but not mountable by loop");
		return -1;
	}
	log_message("core pack " CORE_PACK_ID " verified by SHA-256 and mounted read-only");
	return 0;
}

static void pack_unmount(const char *loopdev)
{
	if (umount2(PACK_MNT, 0) < 0)
		log_message("could not unmount the core pack");
	loop_release(loopdev);
}

static int load_module_store(void)
{
	char loopdev[16] = "", store_blk[24];
	int status, packed;

	/* No stock process sees this mount. Never remount it writable here. */
	if (find_store_mtd(NULL, 0, store_blk, sizeof(store_blk)) < 0 ||
	    mount(store_blk, CACHE_ROOT, "jffs2",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		log_message("cannot mount module store on mtd5 read-only");
		return -1;
	}
	/* The pack is this build's store format; the extracted set on mtd5 is still
	 * accepted so a hub staged before the pack existed keeps booting. */
	packed = pack_mount(loopdev);
	status = load_checked_set(packed == 0 ? PACK_MNT : CACHE_SET);
	if (packed == 0) {
		pack_unmount(loopdev);
		/* A pack that verified as a file but whose contents do not authenticate is
		 * not this build's store: fall back to an extracted set before giving up. */
		if (status < 0)
			status = load_checked_set(CACHE_SET);
	}
	if (umount2(CACHE_ROOT, 0) < 0)
		log_message("could not unmount the read-only module store");
	if (status < 0)
		log_message("refused module store: missing, damaged or mismatched set " MODULE_SET_ID);
	return status;
}

static void load_embedded_recovery(void)
{
	char list[1024], message[96], path[sizeof(CACHE_ROOT) + 96], loopdev[16] = "";
	char *line, *end;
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
	/* The image carries no supplicant (Sprint 2): borrow the userspace binary from the
	 * store on mtd5. It has no vermagic; the nl80211 ABI it speaks to the embedded
	 * rescue modules is stable across these builds. From the core pack only when the
	 * pack's SHA-256 is this build's ID (nothing unverified is ever executed); from
	 * an extracted set as before. */
	{
		char store_blk[24];

		if (find_store_mtd(NULL, 0, store_blk, sizeof(store_blk)) == 0 &&
		    mount(store_blk, CACHE_ROOT, "jffs2",
			  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) == 0) {
			int packed = pack_mount(loopdev);

			if (packed == 0) {
				if (copy_resource(PACK_MNT "/wpa_supplicant", RAM_SUPPLICANT, 0755) == 0)
					log_message("recovery: WPA2 supplicant borrowed from the verified core pack");
				pack_unmount(loopdev);
			} else {
				DIR *sets = opendir(CACHE_ROOT "/kernel6/sets");
				struct dirent entry, *result;

				while (sets && !readdir_r(sets, &entry, &result) && result) {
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
			}
			if (umount2(CACHE_ROOT, 0) < 0)
				log_message("recovery: could not unmount the module store");
		}
	}
	if (access(RAM_SUPPLICANT, X_OK) < 0)
		log_message("recovery: no WPA2 supplicant available (mtd5 has no staged set)");
}
