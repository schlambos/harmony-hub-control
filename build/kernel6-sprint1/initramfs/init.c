// SPDX-License-Identifier: GPL-2.0
#include "nolibc.h"
#include <linux/sockios.h>
#include <mtd/mtd-user.h>

/* nolibc's sleep()/msleep() pass select() a struct timeval with a 64-bit tv_sec; MIPS O32's
 * _newselect reads a 32-bit one, so on this big-endian CPU sleep(4) waited 4 us and every
 * "every 4 s" loop here spun at full CPU. Sleep with O32 nanosleep and its 32-bit timespec. */
#define NR_NANOSLEEP_O32 4166
static void k_msleep(unsigned int ms)
{
	struct { int sec; int nsec; } ts = { (int)(ms / 1000), (int)(ms % 1000) * 1000000 };

	while (my_syscall2(NR_NANOSLEEP_O32, &ts, &ts) == -EINTR)
		;
}
#define msleep(ms) k_msleep(ms)
#define sleep(s) k_msleep((s) * 1000u)

/* The O_* flags must be the MIPS arch values (arch/mips/include/uapi/asm/
 * fcntl.h: O_CREAT 0x0100, O_EXCL 0x0400, O_TRUNC 0x0200, ...). The
 * toolchain headers used for this build carry those values; do not replace
 * them with asm-generic ones (O_CREAT 0100 octal = 64) or file creation
 * silently breaks. */
static char *const env[] = {
	"PATH=/sbin:/bin:/usr/sbin:/usr/bin", "HOME=/home/root",
	"TERM=vt100", NULL
};
static int kmsg;

static void log_message(const char *message)
{
	char line[160];
	int fd;

	snprintf(line, sizeof(line), "sprint1c-init: %s\n", message);
	/* Linux devkmsg_write ratelimits each open /dev/kmsg fd to 10 writes per 5 s;
	 * open fresh so >10 boot messages never silently disappear from dmesg. */
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	write(fd >= 0 ? fd : (kmsg >= 0 ? kmsg : 2), line, strlen(line));
	if (fd >= 0)
		close(fd);
}

static void log_errno(const char *operation)
{
	char message[144];

	snprintf(message, sizeof(message), "%s failed (errno %d)", operation, errno);
	log_message(message);
}

static void set_fault_led(void)
{
	char path[96];
	int i, fd;

	/* 1 = solid red (always shown even if night mode is active). */
	for (i = 0; i < 16; i++) {
		snprintf(path, sizeof(path), "/sys/class/input/input%d/led", i);
		fd = open(path, O_WRONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		write(fd, "1\n", 2);
		close(fd);
		return;
	}
}

static void pid1_safe_halt(const char *reason)
{
	log_message(reason);
	log_message("PID 1 halting safely (never exiting into a 5 s kernel panic loop)");
	set_fault_led();
	for (;;) {
		if (waitpid(-1, NULL, 0) < 0 && errno == ECHILD)
			sleep(60);
	}
}

static void require(int result, const char *operation)
{
	if (result >= 0)
		return;

	log_errno(operation);
	if (getpid() == 1)
		pid1_safe_halt("fatal boot step failed");
	exit(1);
}

static void mount_required(const char *source, const char *target, const char *type,
			   unsigned long flags, const char *options)
{
	require(mount(source, target, type, flags, options), target);
}

static void prepare_wifi(void)
{
	/* SIOCSIFNAME's O32 ifreq: two IFNAMSIZ (16 byte) strings. */
	struct {
		char name[16];
		char new_name[16];
	} request = { "wlan0", "ath0" };
	/* AF_INET/SOCK_DGRAM on MIPS O32 (SOCK_DGRAM is 1 on MIPS). */
	int fd = __sysret(my_syscall3(__NR_socket, 2, 1, 0));
	int tries;

	if (fd < 0) {
		log_message("cannot open Wi-Fi interface control socket");
		return;
	}
	for (tries = 0; tries < 50; tries++) {
		if (!access("/sys/class/net/ath0", F_OK))
			break;
		if (!ioctl(fd, SIOCSIFNAME, &request))
			break;
		if (errno != ENODEV)
			break;
		msleep(100);
	}
	close(fd);
	if (!access("/sys/class/net/ath0", F_OK))
		log_message("Wi-Fi appears as ath0");
	else
		log_message("no ath0; Wi-Fi will not start");
}

static int boot_option(const char *option)
{
	char command_line[1024] = {0};
	int fd = open("/proc/cmdline", O_RDONLY);
	size_t length = strlen(option);
	char *word;

	if (fd < 0)
		return 0;
	read(fd, command_line, sizeof(command_line) - 1);
	close(fd);
	for (word = command_line; (word = strstr(word, option)); word += length) {
		if ((word == command_line || word[-1] == ' ') &&
		    (!word[length] || word[length] == ' ' || word[length] == '\n'))
			return 1;
	}
	return 0;
}

#define RESTORE_REQUEST ".restore-stock-data"
#define RAW_DATA "/mnt/mtd4"
#define DATA_UNAVAILABLE "/var/k6-data-unavailable"
#define RESTORE_READY "/var/k6-restore-ready"

/* nolibc has neither rename() nor readlink(): MIPS O32 system calls */
#ifndef __NR_rename
#define __NR_rename 4038
#endif
#ifndef __NR_readlink
#define __NR_readlink 4085
#endif
#ifndef __NR_renameat2
#define __NR_renameat2 4351
#endif

static int exists(const char *path)
{
	char target[8];

	/* access() follows links: a link that points nowhere still exists */
	return !access(path, F_OK) || my_syscall3(__NR_readlink, path, target, sizeof(target)) >= 0;
}

#include "data-migration.h"

/* Locate an MTD partition by its label in /proc/mtd so the same /init works on both the
 * stock partition map ("cache") and Layout R ("store") without hardcoding fixed indices. */
static int find_mtd_by_label(const char *label, char *chr_dev, size_t csz,
			     char *blk_dev, size_t bsz)
{
	char buf[1024], needle[40];
	int fd = open("/proc/mtd", O_RDONLY | O_CLOEXEC);
	ssize_t n;
	char *line, *nl;

	if (fd < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	snprintf(needle, sizeof(needle), "\"%s\"", label);
	for (line = buf; *line; line = nl ? nl + 1 : line + strlen(line)) {
		char *colon, idx[8];
		size_t idx_len;

		nl = strchr(line, '\n');
		if (nl)
			*nl = '\0';
		if (strncmp(line, "mtd", 3) != 0 || !strstr(line, needle))
			continue;
		colon = strchr(line, ':');
		if (!colon || colon <= line + 3)
			continue;
		idx_len = (size_t)(colon - (line + 3));
		if (idx_len == 0 || idx_len > 4)
			continue;
		memcpy(idx, line + 3, idx_len);
		idx[idx_len] = '\0';
		if (chr_dev && csz)
			snprintf(chr_dev, csz, "/dev/mtd%s", idx);
		if (blk_dev && bsz)
			snprintf(blk_dev, bsz, "/dev/mtdblock%s", idx);
		return 0;
	}
	return -1;
}

static int find_store_mtd(char *chr_dev, size_t csz, char *blk_dev, size_t bsz)
{
	if (find_mtd_by_label("store", chr_dev, csz, blk_dev, bsz) == 0)
		return 0;
	return find_mtd_by_label("cache", chr_dev, csz, blk_dev, bsz);
}

static int find_data_mtd(char *chr_dev, size_t csz, char *blk_dev, size_t bsz)
{
	return find_mtd_by_label("data", chr_dev, csz, blk_dev, bsz);
}

static int find_root_mtd(char *chr_dev, size_t csz, char *blk_dev, size_t bsz)
{
	return find_mtd_by_label("root", chr_dev, csz, blk_dev, bsz);
}

/* Wait up to `seconds` for child; kill it if it is still running. Returns its wait status
 * (0 = exited 0), -1 if it had to be killed. */
static int wait_or_kill(pid_t child, int seconds)
{
	int status = -1, i;

	for (i = 0; i < seconds * 10; i++) {
		pid_t r = waitpid(child, &status, 1 /* WNOHANG */);

		if (r == child)
			return status;
		if (r < 0 && errno != EINTR)
			return -1;
		msleep(100);
	}
	kill(child, 9);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		;
	return -1;
}

/* Stock rcS.local's "bccmd -t bcsp psload -r" can hang under 6.18 (seen on Hub 2: stuck for
 * minutes, and boot never reaches hciattach, hal or luaworks). Called from the heartbeat loop
 * every 4 s: a bccmd that is still running 40 s after it was first seen is killed, so stock
 * rcS.local carries on to hciattach (the chip keeps the PSKEYs it already took). */
static void bccmd_guard(void)
{
	static pid_t seen;
	static int ticks;
	pid_t found = 0;
	DIR *proc = opendir("/proc");
	struct dirent entry, *result;

	if (!proc)
		return;
	while (!readdir_r(proc, &entry, &result) && result) {
		char path[48], comm[32] = {0};
		int fd;

		if (entry.d_name[0] < '1' || entry.d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/comm", entry.d_name);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		read(fd, comm, sizeof(comm) - 1);
		close(fd);
		if (!strncmp(comm, "bccmd", 5)) {
			char stat[64] = {0}, *state;

			snprintf(path, sizeof(path), "/proc/%s/stat", entry.d_name);
			fd = open(path, O_RDONLY);
			if (fd >= 0) {
				read(fd, stat, sizeof(stat) - 1);
				close(fd);
			}
			state = strchr(stat, ')');
			if (state && state[1] == ' ' && state[2] == 'Z')
				continue;	/* already dead, waiting to be reaped */
			found = atoi(entry.d_name);
			break;
		}
	}
	closedir(proc);
	if (!found || found != seen) {
		seen = found;
		ticks = 0;
		return;
	}
	if (++ticks >= 10) {
		kill(found, 9);
		log_message("Bluetooth: killed a bccmd stuck for 40 s (stock rcS.local continues)");
		seen = 0;
		ticks = 0;
	}
}

/* Stock rcS.local asks the CSR8811 for its build name once (bccmd -t bcsp buildname) and gives
 * up on Bluetooth if that fails; stock hal opens hci0 only at start. Under 6.18 on Hub 2 the
 * first attempts after boot time out while later ones answer, so wait here (console already
 * quiet) until the chip answers, at most ~90 s, logging each try. Runs in the stock root. */
static void wake_bluetooth(void)
{
	char *const args[] = { "/usr/sbin/bccmd", "-t", "bcsp", "buildname", NULL };
	char message[96], up[32] = {0};
	int tries, status = -1;

	if (access(args[0], X_OK) || access("/dev/ttyS0", F_OK))
		return;
	for (tries = 1; tries <= 18; tries++) {
		pid_t child = fork();

		if (!child) {
			int null = open("/dev/null", O_RDWR);

			dup2(null, 1);
			dup2(null, 2);
			execve(args[0], args, env);
			_exit(127);
		}
		status = -1;
		if (child > 0)
			status = wait_or_kill(child, 15);
		{
			int fd = open("/proc/uptime", O_RDONLY);

			if (fd >= 0) {
				read(fd, up, sizeof(up) - 1);
				close(fd);
				char *space = strchr(up, ' ');

				if (space)
					*space = 0;
			}
		}
		snprintf(message, sizeof(message), "Bluetooth bccmd try %d at %ss: %s", tries, up,
			 status == 0 ? "answered" : "no answer");
		log_message(message);
		if (status == 0)
			return;
		sleep(5);
	}
}

/* Copy a boot resource to a private path in RAM. */
static int copy_resource(const char *src, const char *dst, mode_t mode)
{
	static char buf[16384];
	int in = open(src, O_RDONLY), out, n, ok = 1;

	if (in < 0)
		return -1;
	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, mode);
	if (out < 0) {
		close(in);
		return -1;
	}
	while ((n = read(in, buf, sizeof(buf))) > 0)
		if (write(out, buf, n) != n)
			ok = 0;
	if (n < 0)
		ok = 0;
	close(in);
	close(out);
	if (!ok)
		unlink(dst);
	return ok ? 0 : -1;
}

#include "module-store.h"

#ifndef __NR_reboot
#define __NR_reboot 4088
#endif
#define K6_REBOOT_MAGIC1	0xfee1dead
#define K6_REBOOT_MAGIC2	672274793
#define K6_REBOOT_RESTART	0x01234567
#define RECOVERY_REQUEST_PATH	CACHE_ROOT "/kernel6/boot/recovery-request"
#define RECOVERY_REQUEST_TMP	CACHE_ROOT "/kernel6/boot/recovery-request.new"

/* One-shot request to the mtd1 loader (finding #8): on a norescue stage-2 a
 * corrupt root/data/core otherwise halts or enters a recovery_root with no
 * network and no USB. Write /kernel6/boot/recovery-request on the store
 * (tmp + fsync + rename + sync + readback) and reboot only once it is safely
 * on flash; the loader then kexecs mtd2 recovery ahead of stage-2. If the
 * request cannot be written, return without rebooting so the caller keeps
 * the current halt/recovery_root behaviour rather than risk a reboot loop.
 * Rescue-equipped images keep recovery_root, which has working modules. */
static int request_recovery_and_reboot(const char *reason)
{
#ifdef K6_NORESCUE
	char store_blk[24], text[64], back[64];
	int fd, length;
	ssize_t n;

	if (find_store_mtd(NULL, 0, store_blk, sizeof(store_blk)) < 0 ||
	    mount(store_blk, CACHE_ROOT, "jffs2", 0, NULL) < 0) {
		log_message("recovery-request: store not mountable; keeping current recovery path");
		return -1;
	}
	mkdir(CACHE_ROOT "/kernel6", 0755);
	mkdir(CACHE_ROOT "/kernel6/boot", 0755);
	length = snprintf(text, sizeof(text), "%s\n", reason);
	fd = open(RECOVERY_REQUEST_TMP, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0 || write(fd, text, length) != length ||
	    my_syscall1(__NR_fsync, fd) < 0) {
		if (fd >= 0)
			close(fd);
		umount2(CACHE_ROOT, 0);
		log_message("recovery-request: cannot write request; keeping current recovery path");
		return -1;
	}
	close(fd);
	if (my_syscall2(__NR_rename, RECOVERY_REQUEST_TMP, RECOVERY_REQUEST_PATH) < 0) {
		umount2(CACHE_ROOT, 0);
		log_message("recovery-request: cannot commit request; keeping current recovery path");
		return -1;
	}
	fd = open(CACHE_ROOT "/kernel6/boot", O_RDONLY);
	if (fd >= 0) {
		my_syscall1(__NR_fsync, fd);
		close(fd);
	}
	my_syscall0(__NR_sync);
	fd = open(RECOVERY_REQUEST_PATH, O_RDONLY | O_NOFOLLOW);
	n = fd >= 0 ? read(fd, back, sizeof(back) - 1) : -1;
	if (fd >= 0)
		close(fd);
	umount2(CACHE_ROOT, 0);
	if (n <= 0 || strncmp(back, reason, strlen(reason)) != 0) {
		log_message("recovery-request: readback failed; keeping current recovery path");
		return -1;
	}
	log_message("recovery-request written and verified; rebooting into the loader for mtd2 recovery");
	my_syscall0(__NR_sync);
	my_syscall4(__NR_reboot, K6_REBOOT_MAGIC1, K6_REBOOT_MAGIC2, K6_REBOOT_RESTART, 0);
	log_message("recovery-request: reboot failed; keeping current recovery path");
	return -1;
#else
	(void)reason;
	return -1;
#endif
}

/* Stock rcS.local runs "hciattach ttyS0 bcsp" (the CSR8811 Bluetooth chip on the SoC UART);
 * Linux 6.18's ar933x_uart calls that port ttyATH0. Same device, stock name. */
static void name_bt_uart(void)
{
	char dev[16] = {0};
	unsigned int major = 0, minor = 0;
	int fd = open("/sys/class/tty/ttyATH0/dev", O_RDONLY);
	char *p;

	if (fd < 0) {
		log_message("no ttyATH0: Bluetooth UART missing");
		return;
	}
	read(fd, dev, sizeof(dev) - 1);
	close(fd);
	for (p = dev; *p >= '0' && *p <= '9'; p++)
		major = major * 10 + (*p - '0');
	if (*p == ':')
		for (p++; *p >= '0' && *p <= '9'; p++)
			minor = minor * 10 + (*p - '0');
	if (mknod("/dev/ttyS0", S_IFCHR | 0660, makedev(major, minor)) == 0)
		log_message("Bluetooth UART ttyATH0 also at /dev/ttyS0");
}

/* Keep the stock watchdog daemon from rebooting the hub if hal is down
 * (sprint 1e: hal is expected to run and touch the file itself; this stays as
 * the safety net so a 6.18 boot can never reboot-loop). Stock /usr/bin/watchdog checks every file in /var/watchdog
 * (symlink to volatile/watchdog, tmpfs) and reboots when one has not been
 * touched within 15 s (WDIOC_SETTIMEOUT 15, polled every 7 s; hal and
 * luaworks touch their own files on stock). This fork touches hal's file
 * every 4 s, memory-only, so it comes back after a power cut with no manual
 * step. */
static void start_heartbeat(void)
{
	static int touched;
	pid_t child = fork();

	if (child < 0)
		return;
	if (child)
		return;
	for (;;) {
		int fd;

		bccmd_guard();
		fd = open("/var/watchdog/hal", O_WRONLY | O_CREAT, 0644);
		if (fd >= 0) {
			if (!touched)
				log_message("heartbeat: touching /var/watchdog/hal");
			touched = 1;
			close(fd);
		}
		sleep(4);
	}
}

/* Recovery serial console only, and it asks for a login: no passwordless root
 * shell on the USB port (Sprint 2, A2). Never started on a normal boot.
 * Only the QEMU test kernel (K6_MALTA_TEST, never built into the Hub image)
 * skips login on ttyS1 so automated guest checks can drive the shell. */
static void start_getty(char *tty)
{
#ifdef K6_MALTA_TEST
	char *const args[] = { "/sbin/getty", "-n", "-l", "/bin/sh",
			       "115200", tty, NULL };
#else
	char *const args[] = { "/sbin/getty", "115200", tty, NULL };
#endif
	pid_t supervisor = fork();

	if (supervisor < 0) {
		log_errno("fork serial console supervisor");
		return;
	}
	if (supervisor)
		return;

	for (;;) {
		pid_t child = fork();

		if (!child) {
			execve(args[0], args, env);
			_exit(127);
		}
		if (child > 0)
			while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
				;
		sleep(1);
	}
}

static void write_marker_soft(const char *path, const char *message)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

	if (fd < 0) {
		log_errno(path);
		return;
	}
	if (write(fd, message, strlen(message)) < 0)
		log_errno(path);
	close(fd);
}

static int copy_data_resource(const char *name, const char *destination, mode_t mode)
{
	char path[160];
	struct statx upper;

	if (lookup_entry("/data/upper", &upper) == 1 && S_ISDIR(upper.stx_mode)) {
		snprintf(path, sizeof(path), "/data/upper/%s", name);
		if (copy_resource(path, destination, mode) == 0)
			return 0;
	}
	snprintf(path, sizeof(path), "/data/%s", name);
	return copy_resource(path, destination, mode);
}

/*
 * Night mode for the front light (#279). The Melodious hub API keeps the setting in
 * /data/codex/night_mode.conf (1 = on; written only when it changes). Re-apply it as soon as the
 * Pimento driver is loaded, so the light does not show green through the boot. No file, or a
 * kernel without the driver's night_mode file, leaves the light as hal drives it. Stock hal
 * knows nothing about it. The data partition is still mounted raw here: the file is in
 * upper/ once migrated, or at the top level of an unmigrated partition.
 */
#define NIGHT_MODE_CONF "data/codex/night_mode.conf"

static void apply_night_mode(void)
{
	char path[96], on = 0;
	struct statx upper;
	int fd, i, n;

	if (lookup_entry("/data/upper", &upper) == 1 && S_ISDIR(upper.stx_mode))
		fd = open("/data/upper/" NIGHT_MODE_CONF, O_RDONLY | O_CLOEXEC);
	else
		fd = open("/data/" NIGHT_MODE_CONF, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = read(fd, &on, 1);
	close(fd);
	if (n != 1 || on != '1')
		return;
	/* input0 on the Hub; malta has PS/2 devices ahead of the test rig's Pimento */
	for (i = 0; i < 16; i++) {
		snprintf(path, sizeof(path), "/sys/class/input/input%d/night_mode", i);
		fd = open(path, O_WRONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		n = write(fd, "1\n", 2);
		close(fd);
		log_message(n == 2 ? "night mode on (the front light shows errors and pairing only)" :
				     "ERROR: cannot enable night mode");
		return;
	}
}

static int mount_data_rw(void)
{
	char cdev[24], bdev[24];
	mtd_info_t info;
	int fd, result;

	if (find_data_mtd(cdev, sizeof(cdev), bdev, sizeof(bdev)) < 0)
		return 0;
	fd = open(cdev, O_RDONLY | O_CLOEXEC);
	/* JFFS2 can accept an rw mount of a partition whose MTD flags forbid writes. */
	if (fd < 0)
		return 0;
	result = ioctl(fd, MEMGETINFO, &info);
	close(fd);
	return result == 0 && (info.flags & MTD_WRITEABLE) &&
	       mount(bdev, "/data", "jffs2", 0, NULL) == 0;
}


/* Sprint 2 (B): the ChipIdea ID pin is not wired and reads "host"; start every boot as a
 * gadget so the stock HID gadget (046d:c129) and the Setup Wizard keep working. Only the
 * USB port service may write "host" later, on a powered OTG adapter. */
static void usb_role_gadget(void)
{
	int fd = open("/sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role",
		      O_WRONLY | O_CLOEXEC);

	if (fd < 0) {
		log_message("USB role file missing; port role left as probed");
		return;
	}
	if (write(fd, "gadget", 6) < 0)
		log_message("USB role: cannot write gadget");
	else
		log_message("USB port starts as gadget (stock HID); host only via the port service");
	close(fd);
}

/* Load the serial gadget from the verified module store (recovery console). The store
 * was mounted read-only and unmounted by load_module_store(); mount it again briefly.
 * With packs the same verified core pack is mounted by loop. */
static void load_recovery_serial(void)
{
	static const char *const mods[] = {
		"phy-ath79-usb.ko", "ci_hdrc.ko", "ci_hdrc_usb2.ko", "usbcore.ko",
		"libcomposite.ko", "u_serial.ko", "usb_f_acm.ko", "usb_f_obex.ko",
		"usb_f_serial.ko", "g_serial.ko", NULL
	};
	char loopdev[16] = "", store_blk[24];
	unsigned int i;
	int packed;

	if (find_store_mtd(NULL, 0, store_blk, sizeof(store_blk)) < 0 ||
	    mount(store_blk, CACHE_ROOT, "jffs2",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		/* The embedded rescue set already loaded the same modules. */
		log_message("recovery serial: module store not mountable; using embedded set");
		return;
	}
	packed = pack_mount(loopdev);
	for (i = 0; mods[i]; i++)
		load_one_module(packed == 0 ? PACK_MNT : CACHE_SET, mods[i]);
	if (packed == 0)
		pack_unmount(loopdev);
	if (umount2(CACHE_ROOT, 0) < 0)
		log_message("recovery serial: could not unmount module store");
	usb_role_gadget();
}

/* Sprint 2 (A5) factory reset, scoped to the data partition.
 *
 * U-Boot appends "factoryreset" to the command line while Pair is held at power-on; with
 * CMDLINE_DTB_EXTEND that flag reaches us. Sprint 2 erased mtd4 AND mtd5, the stock way.
 * That was safe on the two-slot image, where the kernel lived in mtd1 and mtd2. Since
 * #409 the one-slot loader (mtd1) finds the stage-2 6.18 kernel, the module sets and the
 * boot pointers on mtd5: erasing mtd5 here leaves the loader with no stage-2, so it calls
 * fault_halt() (solid red LED) and, because mtd1 is still valid, U-Boot never falls back
 * to mtd2. The hub then needs serial to recover.
 *
 * So a factory reset erases mtd4 ONLY. mtd5 keeps the stage-2 kernel, the module sets
 * and the boot pointers, and the caller mounts the fresh data partition and boots
 * straight back into a fresh 6.18 install (see main()). */
static void factory_reset(void)
{
	char data_chr[24];
	mtd_info_t info;
	struct erase_info_user erase;
	int fd;

	log_message("factory reset requested at boot: erasing data (mtd4) only; mtd5 keeps stage-2 and the module sets");
	umount2("/data", 0);
	if (find_data_mtd(data_chr, sizeof(data_chr), NULL, 0) < 0) {
		log_message("factory reset: data partition label not found; reset incomplete");
		return;
	}
	fd = open(data_chr, O_RDWR | O_CLOEXEC);
	if (fd < 0 || ioctl(fd, MEMGETINFO, &info) < 0) {
		log_message("factory reset: cannot open the data partition; reset incomplete");
		if (fd >= 0)
			close(fd);
		return;
	}
	erase.start = 0;
	erase.length = info.size;
	if (ioctl(fd, MEMERASE, &erase) < 0)
		log_message("factory reset: erase failed on the data partition");
	close(fd);
	log_message("factory reset done; booting into a fresh 6.18 install");
}

static void mount_pstore(void)
{
	mkdir("/sys/fs/pstore", 0755);
	if (mount("pstore", "/sys/fs/pstore", "pstore", 0, NULL) == 0)
		log_message("pstore mounted: the previous boot's record is in /sys/fs/pstore");
	else
		log_message("pstore: nothing mounted (first boot or no record kept)");
}

static void recovery_root(int data_mounted, int restore, int serial_only, int malta,
			  int cache_failed)
{
	static const char *const dirs[] = { "/bin", "/lib", "/sbin", "/usr" };
	static const char *const etc[] = { "passwd", "group", "shells" };
	char path[160], dest[64];
	char *const args[] = { "/bin/sh", "/recovery.sh", NULL };
	int data_moved = 0;
	unsigned int i;

	/* PID 1 must never exit inside recovery_root(): log any error and degrade
	 * gracefully so serial console, LED fault indication, and any working
	 * recovery services stay reachable instead of entering a 5 s panic loop. */
	if (cache_failed)
		write_marker_soft("/var/k6-module-store-unavailable", MODULE_SET_ID "\n");
	write_marker_soft(DATA_UNAVAILABLE,
			  restore ? "Stock data recovery is active. Melodious cannot be installed.\n" :
			  cache_failed ? "The matching module set is unavailable. Melodious cannot be installed.\n" :
			  exists(MIGRATION_REPORT) ? "Data migration is incomplete. Melodious cannot be installed.\n" :
			  "Persistent data is not writable. Melodious cannot be installed.\n");
	for (i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
		snprintf(path, sizeof(path), "/root%s", dirs[i]);
		if (mount(path, dirs[i], NULL, MS_BIND, NULL) < 0)
			log_errno(path);
	}
	for (i = 0; i < sizeof(etc) / sizeof(*etc); i++) {
		snprintf(path, sizeof(path), "/root/etc/%s", etc[i]);
		snprintf(dest, sizeof(dest), "/etc/%s", etc[i]);
		if (copy_resource(path, dest, 0644) < 0)
			log_errno(path);
	}
	if (mkdir("/dev/pts", 0755) < 0 && errno != EEXIST)
		log_errno("mkdir devpts mountpoint");
	if (mount("devpts", "/dev/pts", "devpts", 0, NULL) < 0)
		log_errno("mount /dev/pts");

	if (data_mounted) {
		if (!serial_only) {
			copy_data_resource("etc/wpa_supplicant.conf", "/etc/wpa_supplicant.conf", 0600);
			copy_data_resource("home/root/.ssh/authorized_keys",
					   "/home/root/.ssh/authorized_keys", 0600);
			if (copy_data_resource("etc/dropbear/dropbear_ed25519_host_key",
					       "/etc/recovery-host-key", 0600))
				copy_data_resource("etc/dropbear/dropbear_rsa_host_key",
						   "/etc/recovery-host-key", 0600);
			if (copy_data_resource("data/codex/bin/dropbearmulti", "/ram/dropbear", 0755))
				copy_data_resource("data/rootssh/bin/dropbearmulti", "/ram/dropbear", 0755);
		}
		/* Keep raw mtd4 under /mnt, separate from the recovery root. */
		if (mount("/data", RAW_DATA, NULL, MS_MOVE, NULL) < 0)
			log_errno("move /data to " RAW_DATA);
		else
			data_moved = 1;
	}
	if ((!data_mounted || data_moved) && rmdir("/data") < 0 && errno != ENOENT)
		log_errno("remove unused /data mountpoint");
	if (restore && data_mounted && data_moved)
		write_marker_soft(RESTORE_READY, "Run /init restore-stock-data to flatten mtd4.\n");
	if (!malta && !serial_only)
		load_recovery_serial();
	set_fault_led();
	start_getty(malta ? "ttyS1" : serial_only ? "ttyATH0" : "ttyGS0");
	if (!serial_only) {
		pid_t child;

		prepare_wifi();
		child = fork();
		if (child < 0) {
			log_errno("fork recovery network");
		} else if (!child) {
			execve(args[0], args, env);
			_exit(127);
		}
	}
	log_message("recovery root ready; stock init and the installer are disabled");
	for (;;) {
		if (waitpid(-1, NULL, 0) < 0 && errno == ECHILD)
			sleep(5);
	}
}

#include "restore-stock-data.h"
#include "bluetoothd-wrapper.h"

/* BlueZ 4.101 "Write Class" on 6.18 (README "Hub 2 validation", KERNEL_ADVERSARIAL_REVIEW Area 6).
 *
 * Stock /etc/init.d/rcS runs "/usr/sbin/bluetoothd" with no arguments as soon as
 * /sys/class/bluetooth/hci0 exists, one second before hal starts. On 6.18 (MGMT ver 1.23)
 * bluetoothd 4.101 loads its mgmtops plugin, which reverts hal's HID keyboard class
 * 0x002540 back to 0x000100 (computer) on every Write Class; with the mgmtops plugin
 * disabled (-P noplugin) bluetoothd uses hciops, the 2.6.31 behaviour, and the class
 * sticks. Proven by hand on Hub 2 (README:347-350).
 *
 * The stock squashfs is never modified. Instead, before stock init runs:
 *   1. the real binary is bind-mounted to a second path on the /ram tmpfs, so it stays
 *      reachable once the wrapper shadows it (no copy, so the bytes are the stock ones);
 *   2. a two-line /bin/sh wrapper that execs that path with "-P mgmtops \"$@\"" is
 *      bind-mounted over /usr/sbin/bluetoothd.
 * bluetoothd therefore never starts in mgmtops mode at all, and never races hal.
 * /ram is already bound into the new root when this runs, so the program has to be mounted
 * below /newroot: a mount made on the old /ram now is not visible there. On Hub 2 that left
 * an empty file behind the wrapper, which sh runs as an empty script with exit code 0.
 * Stock 2.6.31 does not run this initramfs, so it is untouched. */
#define BT_TARGET	"/newroot/usr/sbin/bluetoothd"
#define BT_REAL		"/newroot/ram/bluetoothd.real"
#define BT_WRAPPER	"/ram/bluetoothd"

static void bind_bluetoothd_mgmtops(void)
{
	int fd;

	if (access(BT_TARGET, F_OK)) {
		log_message("no /usr/sbin/bluetoothd in this root; skipping the mgmtops wrapper");
		return;
	}
	/* The bind target only has to exist; the mount replaces its contents. */
	fd = open(BT_REAL, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (fd < 0) {
		log_errno("create the real bluetoothd bind target");
		return;
	}
	close(fd);
	if (mount(BT_TARGET, BT_REAL, NULL, MS_BIND, NULL)) {
		log_errno("bind the real bluetoothd");
		return;
	}
	fd = open(BT_WRAPPER, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (fd < 0) {
		log_errno("create the bluetoothd wrapper");
		return;
	}
	if (write(fd, BT_WRAPPER_SCRIPT, sizeof(BT_WRAPPER_SCRIPT) - 1) !=
	    (int)(sizeof(BT_WRAPPER_SCRIPT) - 1))
		log_errno("write the bluetoothd wrapper");
	close(fd);
	if (mount(BT_WRAPPER, BT_TARGET, NULL, MS_BIND, NULL)) {
		log_errno("bind the bluetoothd wrapper");
		return;
	}
	log_message("bluetoothd runs with -P mgmtops (hciops): hal's Write Class 0x002540 sticks");
}

/* The dongle set ID of this build, on the /ram tmpfs. usb_port_service.sh reads it as the
 * only trusted ID; nothing on removable media can influence it. DONGLE_PACK_ID is the
 * SHA-256 of the read-only SquashFS-xz dongle pack file itself, pinned the same way. */
#ifndef DONGLE_SET_ID
#define DONGLE_SET_ID ""
#endif
#ifndef DONGLE_PACK_ID
#define DONGLE_PACK_ID ""
#endif

static void write_ram_id(const char *path, const char *id)
{
	char line[96];
	int fd, length;

	length = snprintf(line, sizeof(line), "%s\n", id);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0444);
	if (fd < 0) {
		log_errno(path);
		return;
	}
	if (write(fd, line, length) != length)
		log_errno(path);
	close(fd);
}

static void write_dongle_id(void)
{
	if (CORE_PACK_ID[0])
		write_ram_id("/ram/codex-core-pack-id", CORE_PACK_ID);
	if (!DONGLE_SET_ID[0]) {
		log_message("no dongle set ID in this build; the optional USB dongle set stays off");
		return;
	}
	write_ram_id("/ram/codex-dongle-id", DONGLE_SET_ID);
	if (DONGLE_PACK_ID[0])
		write_ram_id("/ram/codex-dongle-pack-id", DONGLE_PACK_ID);
}

int main(int argc, char **argv)
{
	char *const init_argv[] = { "/sbin/init", NULL };
	int malta, data_rw, data_mounted, serial_restore, restore, cache_failed = 0;

	if (argc == 2 && !strcmp(argv[1], "restore-stock-data"))
		return restore_stock_data();
	if (argc == 2 && !strcmp(argv[1], "resolve-data-conflicts"))
		return resolve_data_conflicts();

	mount_required("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	/* No console device until g_serial is loaded (and the kernel console is not
	 * on it): before anything else takes fds 0-2, give stock init and its
	 * children a valid stdin/stdout/stderr. */
	{
		int null = open("/dev/null", O_RDWR);

		while (null >= 0 && null < 3)
			null = dup(null);
		if (null > 2)
			close(null);
	}
	kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	mount_required("proc", "/proc", "proc", 0, NULL);
	mount_required("sysfs", "/sys", "sysfs", 0, NULL);
	mount_pstore();
	malta = boot_option("console=ttyS1");
	serial_restore = boot_option("sprint1f.restore=1");

	{
		char root_blk[24], data_blk[24];

		require(find_root_mtd(NULL, 0, root_blk, sizeof(root_blk)), "find root MTD");
		if (mount(root_blk, "/root", "squashfs", MS_RDONLY, NULL) < 0) {
			log_errno("mount root");
			request_recovery_and_reboot("root-unmountable");
			pid1_safe_halt("fatal boot step failed");
		}
		/* The data partition is the writable layer, as on the stock kernel: the overlay's
		 * upper directory is on it, so every write goes to flash. */
		data_mounted = data_rw = mount_data_rw();
		if (!data_rw) {
			log_message("ERROR: cannot mount mtd4 read-write; entering recovery");
			/* Read credentials and boot resources if possible; never layer data over root. */
			data_mounted = find_data_mtd(NULL, 0, data_blk, sizeof(data_blk)) == 0 &&
				       mount(data_blk, "/data", "jffs2", MS_RDONLY, NULL) == 0;
		}
	}
	if (data_rw && boot_option("factoryreset")) {
		factory_reset();
		/* mtd4 is blank now: mount the fresh JFFS2 and carry on with the normal boot,
		 * with the stage-2 kernel, the module sets and the boot pointers still on mtd5. */
		data_mounted = data_rw = mount_data_rw();
		if (!data_rw) {
			log_message("factory reset: cannot mount the erased data partition; entering recovery");
			recovery_root(0, 0, 0, malta, cache_failed);
		}
	}
	restore = serial_restore || (data_rw && exists("/data/" RESTORE_REQUEST));
	mount_required("tmpfs", "/ram", "tmpfs", 0, "mode=0700,size=12m");
	if (!serial_restore && load_module_store() < 0) {
		cache_failed = 1;
		load_embedded_recovery();
	}
	if (restore) {
		log_message("stock data restore requested; entering recovery");
		recovery_root(data_mounted, data_rw, serial_restore, malta, cache_failed);
	}
	if (!data_rw || cache_failed) {
		request_recovery_and_reboot(!data_rw ? "data-unmountable" : "core-unavailable");
		recovery_root(data_mounted, 0, 0, malta, cache_failed);
	}
	/* The stock kernel overlays the flat partition. With overlayfs any
	 * raw entry left beside upper/ is hidden from the running system. */
	if (migrate_data("/data", 0) != MIGRATION_OK) {
		log_message("ERROR: data migration incomplete; entering recovery (see " MIGRATION_REPORT ")");
		recovery_root(data_mounted, 0, 0, malta, 0);
	}
	if (mount("overlay", "/newroot", "overlay", 0,
		  "lowerdir=/root,upperdir=/data/upper,workdir=/data/work,index=off") < 0) {
		log_message("ERROR: cannot mount persistent overlay; entering recovery");
		request_recovery_and_reboot("overlay-unmountable");
		recovery_root(data_mounted, 0, 0, malta, 0);
	}
	log_message("mounted stock squashfs with the data partition (mtd4) as the writable upper layer");
	apply_night_mode();
	/* Sprint 2 (A6): /cache never lands on flash. Logitech's crash logs and OTA staging
	 * wrote into /cache, which was mtd4's upper layer; give the running system a RAM
	 * /cache instead (USB storage, when present, is offered by the storage service). */
	if (mount("tmpfs", "/newroot/cache", "tmpfs", 0, "mode=0755,size=8m") < 0)
		log_message("could not put /cache in RAM; /cache stays on the data partition");
	else
		log_message("/cache is in RAM (no flash writes from crash logs or OTA staging)");
	name_bt_uart();

	prepare_wifi();
	/* /ram has to be visible in the new root for the WPA3 marker and for the bluetoothd
	 * wrapper below, so bind it unconditionally. It is a 12 MiB tmpfs: never flash. */
	if (mkdir("/newroot/ram", 0755) && errno != EEXIST)
		log_message("could not create /ram in the new root");
	else if (mount("/ram", "/newroot/ram", NULL, MS_BIND, NULL))
		log_message("could not bind /ram into the new root; WPA3 options stay greyed out");
	/* rcS.local invokes this absolute path. Keep its arguments and the
	 * stock config file; serve a supplicant that speaks nl80211 from RAM.
	 * Under Layout R's slim root, the 427 KB stock WEXT wpa_supplicant is
	 * removed, so create the empty mountpoint on the overlay if absent.
	 */
	if (access("/newroot/usr/sbin/wpa_supplicant", F_OK) != 0) {
		int stub = open("/newroot/usr/sbin/wpa_supplicant",
				O_WRONLY | O_CREAT | O_TRUNC, 0755);
		if (stub >= 0)
			close(stub);
	}
	if (mount("/ram/wpa_supplicant", "/newroot/usr/sbin/wpa_supplicant", NULL, MS_BIND, NULL)) {
		log_message("failed to bind the nl80211 supplicant: Wi-Fi will not associate");
	} else {
		/* WPA3 capability marker for codex_webui/codex_portal feature
		 * detection (wifi_sae_supported): only an initramfs that ships
		 * with the SAE-capable supplicant in the verified module store
		 * writes this, and only once that store-supplicant is the one
		 * bound above. It lives on the /ram tmpfs, bind-mounted into
		 * the new root so it survives the chroot but is RAM-backed:
		 * after a reboot or a rollback to an older image it is gone,
		 * never a stale positive. */
		int marker = open("/ram/codex-wpa3-capable", O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (marker >= 0) {
			if (write(marker, "sae\n", 4) < 0)
				log_message("could not write the WPA3 capability marker");
			close(marker);
			log_message("WPA3-capable supplicant bound; capability marker at /ram/codex-wpa3-capable");
		}
	}
	/* BlueZ 4.101 Write Class: run bluetoothd with the mgmtops plugin disabled. */
	bind_bluetoothd_mgmtops();
	/* The optional USB dongle set is pinned the same way the core module set is: the ID
	 * compiled into this image, written to RAM. usb_port_service.sh refuses any set whose
	 * manifest does not hash to it, so a set from another build, or one that only agrees
	 * with itself on removable media, is never loaded. */
	write_dongle_id();
	mount_required("/dev", "/newroot/dev", NULL, MS_MOVE, NULL);
	require(mkdir("/newroot/dev/pts", 0755), "mkdir devpts mountpoint");
	mount_required("/sys", "/newroot/sys", NULL, MS_MOVE, NULL);
	mount_required("/proc", "/newroot/proc", NULL, MS_MOVE, NULL);
	require(chdir("/newroot"), "chdir to overlay");
	mount_required(".", "/", NULL, MS_MOVE, NULL);
	require(chroot("."), "chroot to overlay");
	require(chdir("/"), "chdir to new root");

	usb_role_gadget();
	start_heartbeat();
	log_message("handing over to stock /sbin/init");
	if (malta)
		start_getty("ttyS1");
	/* The UART is the CSR8811 Bluetooth link (stock U-Boot passes console=none). The kernel's
	 * early console still prints there, and its messages break bccmd/hciattach's BCSP: from
	 * here on only emergencies reach the console (dmesg -n 1). dmesg/logread keep everything. */
	if (!malta) {
		my_syscall3(__NR_syslog, 8 /* SYSLOG_ACTION_CONSOLE_LEVEL */, 0, 1);
		wake_bluetooth();
	}
	require(execve(init_argv[0], init_argv, env), "exec stock init");
	return 1;
}
