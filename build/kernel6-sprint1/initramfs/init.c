// SPDX-License-Identifier: GPL-2.0
#include "nolibc.h"
#include <linux/sockios.h>

/* The toolchain headers' O_* values do not match this MIPS kernel
 * (asm-generic/fcntl.h): e.g. their O_CREAT is 0x100, the kernel's is
 * 0100 (octal) = 64. open() with the wrong flags silently never creates
 * files (the sprint-1d heartbeat created nothing at boot for exactly
 * this reason). Pin the kernel's octal spellings. */
#undef O_CREAT
#undef O_EXCL
#undef O_TRUNC
#undef O_APPEND
#undef O_NONBLOCK
#undef O_CLOEXEC
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_NONBLOCK 04000
#define O_CLOEXEC 02000000

static char *const env[] = {
	"PATH=/sbin:/bin:/usr/sbin:/usr/bin", "HOME=/home/root",
	"TERM=vt100", NULL
};
static int kmsg;

static void log_message(const char *message)
{
	char line[160];

	snprintf(line, sizeof(line), "sprint1c-init: %s\n", message);
	write(kmsg >= 0 ? kmsg : 2, line, strlen(line));
}

static void require(int result, const char *operation)
{
	if (result >= 0)
		return;

	char message[120];

	snprintf(message, sizeof(message), "%s failed (errno %d)", operation, errno);
	log_message(message);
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

static int test_console(void)
{
	char command_line[1024] = {0};
	int fd = open("/proc/cmdline", O_RDONLY);

	if (fd < 0)
		return 0;
	read(fd, command_line, sizeof(command_line) - 1);
	close(fd);
	return strstr(command_line, "console=ttyS1 ") != NULL;
}

/* Sprint 1d HAL shims, all RAM-only so nothing derived from the stock
 * `hal` binary is ever written to flash or the repo.
 *
 * Stock hal expects sysfs files that only exist with the 2.6.31 input
 * driver, and it crashes (read from NULL+0x48 in fread, exit 139) when they
 * are missing: /sys/class/input/input0/led is opened O_RDWR and its
 * failure is fatal, while fopen("/sys/{devices/virtual,class}/input/input0/
 * {usbdcp,tde}","r") is used unchecked. The kernel cannot create sysfs
 * entries from userspace, so patch_hal rewrites those four path strings to
 * /var/volatile/hal_* files (created by start_heartbeat) in a RAM copy of
 * the binary, bind-mounted over /usr/bin/hal before stock init runs.
 * Contents: hal reads one byte and compares it with '1'; "0" keeps us in
 * the normal (non-TDE, non-nart) boot path.
 *
 * Stock rcS also exports LD_PRELOAD=/lib/libcrashlog.so globally, under
 * which stock hal crashes inside ld-uClibc's symbol lookup (wild symbol
 * name 0x7a..0x7b..; sh, busybox and watchdog are fine with the preload, so
 * the crash needs crashlog+hal together). Run hal without the preload
 * (patch_rcs); the crash logger stays enabled for every other process.
 */
#define HAL_PATCH_BUF 524288
static char patch_buf[HAL_PATCH_BUF];

/* Binary-safe search for needle[0..nlen) in buf[..total], starting at
 * `from`; returns the index or -1. */
static int find_sub(const char *buf, int total, int from,
		    const char *needle, int nlen)
{
	int i, j;

	if (nlen < 1)
		return -1;
	for (i = from; i + nlen <= total; i++) {
		for (j = 0; j < nlen; j++)
			if (buf[i + j] != needle[j])
				break;
		if (j == nlen)
			return i;
	}
	return -1;
}

/* Copy src to dst, replacing every occurrence of each old string found in
 * `olds` with the matching `news` entry (counts must match). Binary-safe
 * (the stock hal contains NUL bytes). A replacement is never rescanned, so
 * a new string containing an old one cannot loop. Patching only happens in
 * RAM; on any anomaly dst is left unpatched (the caller logs and boots
 * stock), never a partial or oversized file. */
static void patch_file(const char *src, const char *dst, int mode,
		       const char *const *olds, const char *const *news, int count)
{
	int infd, outfd, i;
	int total = 0;

	infd = open(src, O_RDONLY);
	if (infd < 0)
		return;
	for (;;) {
		int n = read(infd, patch_buf + total, sizeof(patch_buf) - 1 - total);

		if (n <= 0)
			break;
		total += n;
	}
	close(infd);
	for (i = 0; i < count; i++) {
		int old_len = strlen(olds[i]);
		int new_len = strlen(news[i]);
		int hits = 0;
		int scan = 0;

		for (;;) {
			int pos = find_sub(patch_buf, total, scan, olds[i], old_len);

			if (pos < 0)
				break;
			hits++;
			if (total + new_len - old_len >= (int)sizeof(patch_buf))
				break;
			memmove(patch_buf + pos + new_len,
				patch_buf + pos + old_len, total - (pos + old_len));
			memcpy(patch_buf + pos, news[i], new_len);
			total += new_len - old_len;
			scan = pos + new_len;
		}
		if (hits < 1)
			log_message("hal shim: expected string not found");
	}
	if (total < 1 || total >= (int)sizeof(patch_buf)) {
		log_message("hal shim: patched size out of range, stock kept");
		return;
	}
	outfd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (outfd < 0)
		return;
	{
		int done = 0;

		while (done < total) {
			int n = write(outfd, patch_buf + done, total - done);

			if (n <= 0)
				break;
			done += n;
		}
		if (done != total) {
			log_message("hal shim: short write, stock kept");
			unlink(dst);
			close(outfd);
			return;
		}
	}
	close(outfd);
}

static void prepare_hal_shims(void)
{
	static const char *const hal_old[] = {
		"/sys/class/input/input0/led",
		"/sys/devices/virtual/input/input0/usbdcp",
		"/sys/class/input/input0/usbdcp",
		"/sys/devices/virtual/input/input0/tde",
	};
	static const char *const hal_new[] = {
		"/var/volatile/hal_led",
		"/var/volatile/hal_usbdcp",
		"/var/volatile/hal_usbdcp",
		"/var/volatile/hal_tde",
	};
	static const char *const rcs_old[] = {
		"/usr/bin/hal -f -s",
	};
	static const char *const rcs_new[] = {
		"LD_PRELOAD= /usr/bin/hal -f -s",
	};

	patch_file("/root/usr/bin/hal", "/ram/hal.patched", 0755,
		   hal_old, hal_new, 4);
	patch_file("/root/etc/init.d/rcS", "/ram/rcS.patched", 0755,
		   rcs_old, rcs_new, 1);
	if (!mount("/ram/hal.patched", "/newroot/usr/bin/hal", NULL, MS_BIND, NULL))
		log_message("hal shim: patched hal bound over /usr/bin/hal");
	else
		log_message("hal shim: hal bind failed; stock hal will run");
	if (!mount("/ram/rcS.patched", "/newroot/etc/init.d/rcS", NULL, MS_BIND, NULL))
		log_message("hal shim: patched rcS bound (hal without preload)");
	else
		log_message("hal shim: rcS bind failed; preload stays for hal");
}

/* Test-only: keep the stock watchdog daemon from rebooting the hub while
 * hal is down. Stock /usr/bin/watchdog checks every file in /var/watchdog
 * (symlink to volatile/watchdog, tmpfs) and reboots when one has not been
 * touched within 15 s (WDIOC_SETTIMEOUT 15, polled every 7 s; hal and
 * luaworks touch their own files on stock). This fork touches hal's file
 * every 4 s, memory-only, so it comes back after a power cut with no manual
 * step. Remove once hal runs and touches the file itself. */
static void make_file_once(const char *path, const char *content)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);

	if (fd >= 0) {
		write(fd, content, strlen(content));
		close(fd);
	}
}

static void start_heartbeat(void)
{
	pid_t child = fork();

	if (child < 0)
		return;
	if (child)
		return;
	for (;;) {
		int fd;

		if (!access("/var/volatile", F_OK)) {
			make_file_once("/var/volatile/hal_led", "0\n");
			make_file_once("/var/volatile/hal_usbdcp", "0\n");
			make_file_once("/var/volatile/hal_tde", "0\n");
		}
		fd = open("/var/watchdog/hal", O_WRONLY | O_CREAT, 0644);
		if (fd >= 0)
			close(fd);
		sleep(4);
	}
}

static void start_getty(char *tty)
{
	char *const args[] = { "/sbin/getty", "-n", "-l", "/bin/sh",
			       "115200", tty, NULL };
	pid_t supervisor = fork();

	require(supervisor, "fork serial console supervisor");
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

int main(void)
{
	char *const init_argv[] = { "/sbin/init", NULL };
	int malta;

	mount_required("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	mount_required("proc", "/proc", "proc", 0, NULL);
	mount_required("sysfs", "/sys", "sysfs", 0, NULL);
	malta = test_console();

	mount_required("/dev/mtdblock3", "/root", "squashfs", MS_RDONLY, NULL);
	mount_required("/dev/mtdblock4", "/data", "jffs2", MS_RDONLY, NULL);
	mount_required("tmpfs", "/ram", "tmpfs", 0, "mode=0700,size=12m");
	require(mkdir("/ram/upper", 0755), "mkdir overlay upper");
	require(mkdir("/ram/work", 0700), "mkdir overlay work");
	mount_required("overlay", "/newroot", "overlay", 0,
		       "lowerdir=/data:/root,upperdir=/ram/upper,workdir=/ram/work,index=off");
	log_message("mounted stock squashfs and JFFS2 read-only with a tmpfs upper");

	prepare_wifi();
	/* rcS.local invokes this absolute path. Keep its arguments and the
	 * stock config file; serve a supplicant that speaks nl80211 from RAM.
	 */
	mount_required("/wpa_supplicant", "/newroot/usr/sbin/wpa_supplicant", NULL, MS_BIND, NULL);
	prepare_hal_shims();
	mount_required("/dev", "/newroot/dev", NULL, MS_MOVE, NULL);
	require(mkdir("/newroot/dev/pts", 0755), "mkdir devpts mountpoint");
	mount_required("/sys", "/newroot/sys", NULL, MS_MOVE, NULL);
	mount_required("/proc", "/newroot/proc", NULL, MS_MOVE, NULL);
	require(chdir("/newroot"), "chdir to overlay");
	mount_required(".", "/", NULL, MS_MOVE, NULL);
	require(chroot("."), "chroot to overlay");
	require(chdir("/"), "chdir to new root");

	start_heartbeat();
	start_getty(malta ? "ttyS1" : "ttyGS0");
	log_message("handing over to stock /sbin/init");
	require(execve(init_argv[0], init_argv, env), "exec stock init");
	return 1;
}
