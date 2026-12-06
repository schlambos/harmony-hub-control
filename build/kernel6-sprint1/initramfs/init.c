// SPDX-License-Identifier: GPL-2.0
#include "nolibc.h"
#include <linux/sockios.h>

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

/* Test-only: keep the stock watchdog daemon from rebooting the hub while
 * hal is down. Stock /usr/bin/watchdog checks every file in /var/watchdog
 * (symlink to volatile/watchdog, tmpfs) and reboots when one has not been
 * touched within 15 s (WDIOC_SETTIMEOUT 15, polled every 7 s; hal and
 * luaworks touch their own files on stock). This fork touches hal's file
 * every 4 s, memory-only, so it comes back after a power cut with no manual
 * step. Remove once hal runs and touches the file itself. */
static void start_heartbeat(void)
{
	pid_t child = fork();

	if (child < 0)
		return;
	if (child)
		return;
	for (;;) {
		int fd = open("/var/watchdog/hal", O_WRONLY | O_CREAT, 0644);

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
