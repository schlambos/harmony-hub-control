// SPDX-License-Identifier: GPL-2.0
#include "nolibc.h"
#include <linux/sockios.h>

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

/* Sprint 1e: the modules (Wi-Fi, Bluetooth, the Hub drivers) and the nl80211 supplicant live
 * on the data partition, staged from the stock kernel: /data/kernel6/<release>/ on the Hub,
 * /data/data/... here (the JFFS2 root is the overlay's top layer). load.list names the
 * modules in dependency order. A missing or bad module is logged and skipped, so the boot
 * still reaches SSH-less stock init and the USB console.
 */
/* mtd4 is mounted at /data here. Its contents move into /data/upper (the overlay's upper
 * layer, below) at the first read-write boot, so the modules are at /data/upper/data/kernel6;
 * the old place is read when the partition has not been moved (read-only fallback). */
#define MODDIR_UPPER "/data/upper/data/kernel6/" KRELEASE
#define MODDIR_FLAT "/data/data/kernel6/" KRELEASE
#ifndef __NR_finit_module
#define __NR_finit_module 4348	/* MIPS O32 */
#endif

static const char *moddir = MODDIR_UPPER;

static int load_modules(void)
{
	static char list[2048];
	char path[160], message[160];
	int fd, n, loaded = 0;
	char *line, *next;

	fd = open(MODDIR_UPPER "/load.list", O_RDONLY);
	if (fd < 0) {
		moddir = MODDIR_FLAT;
		fd = open(MODDIR_FLAT "/load.list", O_RDONLY);
	}
	if (fd < 0) {
		log_message("no load.list in " MODDIR_UPPER " or " MODDIR_FLAT ": no modules, no Wi-Fi");
		return 0;
	}
	n = read(fd, list, sizeof(list) - 1);
	close(fd);
	if (n <= 0)
		return 0;
	list[n] = 0;
	for (line = list; *line; line = next) {
		next = strchr(line, '\n');
		if (next)
			*next++ = 0;
		else
			next = line + strlen(line);
		if (!*line)
			continue;
		snprintf(path, sizeof(path), "%s/%s", moddir, line);
		fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0 || my_syscall3(__NR_finit_module, fd, "", 0) < 0) {
			snprintf(message, sizeof(message), "module %s failed", line);
			log_message(message);
		} else {
			loaded++;
		}
		if (fd >= 0)
			close(fd);
	}
	snprintf(message, sizeof(message), "%d modules loaded from %s", loaded, moddir);
	log_message(message);
	return loaded;
}

/* nolibc has neither rename() nor readlink(): MIPS O32 system calls */
#ifndef __NR_rename
#define __NR_rename 4038
#endif
#ifndef __NR_readlink
#define __NR_readlink 4085
#endif

static int exists(const char *path)
{
	char target[8];

	/* access() follows links: a link that points nowhere still exists */
	return !access(path, F_OK) || my_syscall3(__NR_readlink, path, target, sizeof(target)) >= 0;
}

/* The stock kernel's initramfs unions mtd4's root over the squashfs (unionfs). Overlayfs needs
 * its upper and work directories side by side on the same file system, so on 6.18 the
 * partition's top level moves into /data/upper (as Harmony-NG's 6.18 /init does). Every boot
 * moves any top-level entry left outside upper/ and work/ (a move cut short by a power loss),
 * and never over one already in upper/. A rename inside JFFS2 writes no file data. */
static void move_data_into_upper(void)
{
	DIR *dir = opendir("/data");
	struct dirent entry, *result;
	char from[300], to[300], message[340];
	int moved = 0;

	if (!dir) {
		log_message("cannot read /data: no data partition move");
		return;
	}
	if (mkdir("/data/upper", 0755) < 0 && errno != EEXIST)
		log_message("cannot create /data/upper");
	if (mkdir("/data/work", 0700) < 0 && errno != EEXIST)
		log_message("cannot create /data/work");
	while (!readdir_r(dir, &entry, &result) && result) {
		const char *name = entry.d_name;

		if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, "upper") ||
		    !strcmp(name, "work"))
			continue;
		snprintf(from, sizeof(from), "/data/%s", name);
		snprintf(to, sizeof(to), "/data/upper/%s", name);
		if (exists(to)) {
			snprintf(message, sizeof(message), "data: %s is already in upper/, left at the top", name);
			log_message(message);
			continue;
		}
		if (my_syscall2(__NR_rename, from, to) < 0) {
			snprintf(message, sizeof(message), "data: cannot move %s into upper/", name);
			log_message(message);
			continue;
		}
		moved++;
	}
	closedir(dir);
	if (moved) {
		snprintf(message, sizeof(message), "data: moved %d top-level entries into upper/", moved);
		log_message(message);
	}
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

/* Copy src to a new executable dst (RAM): the file mode on /data does not matter. 0 on success. */
static int copy_executable(const char *src, const char *dst)
{
	static char buf[16384];
	int in = open(src, O_RDONLY), out, n, ok = 1;

	if (in < 0)
		return -1;
	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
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
	char supplicant[200];
	int malta, data_rw;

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
	malta = test_console();

	mount_required("/dev/mtdblock3", "/root", "squashfs", MS_RDONLY, NULL);
	/* The data partition is the writable layer, as on the stock kernel: the overlay's upper
	 * directory is on it, so every write goes to flash. */
	data_rw = mount("/dev/mtdblock4", "/data", "jffs2", 0, NULL) == 0;
	if (data_rw)
		move_data_into_upper();
	else
		mount_required("/dev/mtdblock4", "/data", "jffs2", MS_RDONLY, NULL);
	load_modules();
	name_bt_uart();
	mount_required("tmpfs", "/ram", "tmpfs", 0, "mode=0700,size=12m");
	if (data_rw && mount("overlay", "/newroot", "overlay", 0,
			     "lowerdir=/root,upperdir=/data/upper,workdir=/data/work,index=off") == 0) {
		log_message("mounted stock squashfs with the data partition (mtd4) as the writable upper layer");
	} else {
		/* Last resort so the hub still boots (Wi-Fi, SSH): the data partition read-only
		 * with a RAM upper. Nothing written survives a reboot in this mode. */
		log_message("data partition not writable: read-only data with a RAM upper (writes do not persist)");
		require(mkdir("/ram/upper", 0755), "mkdir overlay upper");
		require(mkdir("/ram/work", 0700), "mkdir overlay work");
		mount_required("overlay", "/newroot", "overlay", 0,
			       !access("/data/upper", F_OK) ?
			       "lowerdir=/data/upper:/root,upperdir=/ram/upper,workdir=/ram/work,index=off" :
			       "lowerdir=/data:/root,upperdir=/ram/upper,workdir=/ram/work,index=off");
	}

	prepare_wifi();
	/* rcS.local invokes this absolute path. Keep its arguments and the
	 * stock config file; serve a supplicant that speaks nl80211 from RAM.
	 */
	snprintf(supplicant, sizeof(supplicant), "%s/wpa_supplicant", moddir);
	if (copy_executable(supplicant, "/ram/wpa_supplicant") ||
	    mount("/ram/wpa_supplicant", "/newroot/usr/sbin/wpa_supplicant", NULL, MS_BIND, NULL))
		log_message("no nl80211 supplicant on /data: Wi-Fi will not associate");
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
