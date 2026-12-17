/*
 * hub-vm early init (PID 1 in the initramfs, statically linked).
 *
 * The stock kernel's initrd linuxrc is not in the extracted rootfs, and
 * the hub's BusyBox has no chroot/switch_root/pivot_root applets, so this
 * small helper does the boot loader's job and nothing else:
 *
 *   1. mount the flash partitions by their mtdparts labels (root squashfs
 *      ro, data jffs2 rw, cache jffs2 rw) at the stock sizes;
 *   2. migrate the flat data partition into upper/ + work/ subdirectories
 *      (overlayfs requires upperdir and workdir to be separate subtrees;
 *      the stock kernel's unionfs overlaid the flat partition directly.
 *      One-time per flash copy, renames only, nothing is rewritten);
 *   3. overlay squashfs+upper on /newroot, bind the stock mount points
 *      (mnt/root, mnt/data, cache) and proc/sys/dev into it;
 *   4. optionally bind-mount the VM stubs (hubvm_stubs on the kernel
 *      command line, see run.sh --stub-hal);
 *   5. bring eth0 up with the stock BusyBox ifconfig/udhcpc (QEMU
 *      user-mode DHCP), chroot into the merged root and exec the hub's
 *      own /sbin/init. From there everything is stock.
 *
 * On a fatal mount failure it drops to a shell on the console instead of
 * panicking, so a boot problem is debuggable from the serial log.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MS_MOVE
#define MS_MOVE 8192
#endif

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

static int xmount(const char *src, const char *target, const char *type,
                  unsigned long flags, const char *data) {
    if (mount(src, target, type, flags, data) < 0) {
        logmsg("hubvm: mount %s on %s failed: %s", src, target, strerror(errno));
        return -1;
    }
    return 0;
}

static int xbind(const char *src, const char *target) {
    if (mount(src, target, NULL, MS_BIND, NULL) < 0) {
        logmsg("hubvm: bind %s -> %s failed: %s", src, target, strerror(errno));
        return -1;
    }
    return 0;
}

static void mkdir_p(const char *path) {
    char buf[512];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return;
    memcpy(buf, path, len + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int proc_has_fs(const char *fs) {
    FILE *f = fopen("/proc/filesystems", "r");
    if (!f) return 0;
    char line[256];
    size_t len = strlen(fs);
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = strstr(line, fs);
        if (p && (p == line || p[-1] == '\t' || p[-1] == ' ') &&
            (p[len] == '\n' || p[len] == '\0' || p[len] == ' ')) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

/* Find /dev/mtdblockN for a partition by its /proc/mtd label ("root"). */
static int find_mtd(const char *label, char *out, size_t outlen) {
    FILE *f = fopen("/proc/mtd", "r");
    if (!f) return -1;
    char line[256], quoted[64];
    snprintf(quoted, sizeof(quoted), "\"%s\"", label);
    int found = -1;
    while (fgets(line, sizeof(line), f)) {
        unsigned int num;
        if (sscanf(line, "mtd%u:", &num) == 1 && strstr(line, quoted)) {
            snprintf(out, outlen, "/dev/mtdblock%u", num);
            found = 0;
            break;
        }
    }
    fclose(f);
    return found;
}

static int cmdline_has(const char *needle) {
    FILE *f = fopen("/proc/cmdline", "r");
    if (!f) return 0;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static void drop_to_shell(const char *why) {
    logmsg("hubvm: %s; dropping to a shell (initramfs busybox)", why);
    char *args[] = {"/bin/sh", NULL};
    char *env[] = {"PATH=/bin:/sbin", NULL};
    execve("/bin/sh", args, env);
    logmsg("hubvm: exec /bin/sh failed: %s", strerror(errno));
    for (;;) pause();
}

/* Run one stock BusyBox applet binary (argv[0] selects the applet). */
static void run_applet(const char *path, char *const args[]) {
    pid_t pid = fork();
    if (pid == 0) {
        char *env[] = {"PATH=/bin:/sbin", NULL};
        execve(path, args, env);
        _exit(127);
    }
    if (pid > 0) {
        int st;
        waitpid(pid, &st, 0);
    }
}

/*
 * One-time per flash copy: move the flat data partition's entries into
 * upper/ so overlayfs can use upper/ as upperdir with work/ beside it.
 * Renames only (same filesystem); an already-migrated partition (upper/
 * with the stock entries in it) is left alone.
 */
static int migrate_data(const char *data_dir) {
    char upper[512], work[512];
    snprintf(upper, sizeof(upper), "%s/upper", data_dir);
    snprintf(work, sizeof(work), "%s/work", data_dir);
    if (exists(upper)) {
        mkdir(work, 0755);
        return 0;
    }
    if (mkdir(upper, 0755) < 0 || mkdir(work, 0755) < 0) {
        logmsg("hubvm: cannot create %s or %s: %s", upper, work, strerror(errno));
        return -1;
    }
    DIR *d = opendir(data_dir);
    if (!d) return -1;
    struct dirent *de;
    int moved = 0;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0 ||
            strcmp(de->d_name, "upper") == 0 || strcmp(de->d_name, "work") == 0)
            continue;
        char src[512], dst[512];
        snprintf(src, sizeof(src), "%s/%s", data_dir, de->d_name);
        snprintf(dst, sizeof(dst), "%s/%s", upper, de->d_name);
        if (rename(src, dst) < 0)
            logmsg("hubvm: migrate rename %s failed: %s", src, strerror(errno));
        else
            moved++;
    }
    closedir(d);
    logmsg("hubvm: migrated flat data partition into upper/ (%d entries)", moved);
    return 0;
}

int main(void) {
    logmsg("hubvm: pivot helper starting");

    xmount("proc", "/proc", "proc", 0, NULL);
    xmount("sysfs", "/sys", "sysfs", 0, NULL);
    int have_devtmpfs = proc_has_fs("devtmpfs");
    int have_unionfs = proc_has_fs("unionfs");
    int use_stubs = cmdline_has("hubvm_stubs");
    int debug_shell = cmdline_has("hubvm_debugshell");
    if (have_devtmpfs)
        xmount("devtmpfs", "/dev", "devtmpfs", 0, NULL);

    mkdir_p("/mnt/root");
    mkdir_p("/mnt/data");
    mkdir_p("/mnt/cache");
    mkdir_p("/newroot");

    char root_dev[64] = "", data_dev[64] = "", cache_dev[64] = "";
    find_mtd("root", root_dev, sizeof(root_dev));
    find_mtd("data", data_dev, sizeof(data_dev));
    find_mtd("cache", cache_dev, sizeof(cache_dev));
    logmsg("hubvm: partitions root=%s data=%s cache=%s", root_dev, data_dev, cache_dev);
    if (!root_dev[0] || !data_dev[0])
        drop_to_shell("stock partitions not found");

    if (xmount(root_dev, "/mnt/root", "squashfs", MS_RDONLY, NULL) < 0)
        drop_to_shell("squashfs root mount failed");
    if (xmount(data_dev, "/mnt/data", "jffs2", 0, NULL) < 0)
        drop_to_shell("data jffs2 mount failed");
    if (cache_dev[0])
        xmount(cache_dev, "/mnt/cache", "jffs2", 0, NULL);

    if (have_unionfs) {
        if (xmount("none", "/newroot", "unionfs", 0,
                   "dirs=/mnt/data=rw:/mnt/root=ro") < 0)
            drop_to_shell("unionfs mount failed");
        if (!exists("/newroot/cache")) mkdir_p("/newroot/cache");
        if (!exists("/newroot/proc")) mkdir_p("/newroot/proc");
        if (!exists("/newroot/sys")) mkdir_p("/newroot/sys");
        if (cache_dev[0] && mount("/mnt/cache", "/newroot/cache", NULL, MS_MOVE, NULL) < 0)
            logmsg("hubvm: move /mnt/cache -> /newroot/cache failed: %s", strerror(errno));
        if (have_devtmpfs)
            xmount("devtmpfs", "/newroot/dev", "devtmpfs", 0, NULL);
    } else {
        if (migrate_data("/mnt/data") < 0)
            drop_to_shell("data migration failed");

        if (xmount("overlay", "/newroot", "overlay", 0,
                   "lowerdir=/mnt/root,upperdir=/mnt/data/upper,"
                   "workdir=/mnt/data/work,index=off") < 0)
            drop_to_shell("overlay mount failed");

        mkdir_p("/newroot/mnt/root");
        mkdir_p("/newroot/mnt/data");
        mkdir_p("/newroot/cache");
        xbind("/mnt/root", "/newroot/mnt/root");
        xbind("/mnt/data", "/newroot/mnt/data");
        if (cache_dev[0])
            xbind("/mnt/cache", "/newroot/cache");

        xmount("proc", "/newroot/proc", "proc", 0, NULL);
        xmount("sysfs", "/newroot/sys", "sysfs", 0, NULL);
        xmount("devtmpfs", "/newroot/dev", "devtmpfs", 0, NULL);
    }

    if (use_stubs) {
        logmsg("hubvm: binding VM stubs (hal, hcitool, codex_hal_ltcp)");
        xbind("/hubvm-stubs/hal", "/newroot/usr/bin/hal");
        xbind("/hubvm-stubs/hcitool", "/newroot/usr/bin/hcitool");
        xbind("/hubvm-stubs/codex_hal_ltcp",
              "/newroot/data/codex/bin/codex_hal_ltcp");
    }

    /* QEMU user-mode DHCP before stock init, so the engine and
     * netmonitor see a non-loopback address like on a hub's Wi-Fi. The
     * -s script assigns the lease: the stock rootfs has no udhcpc
     * default script, so a bare udhcpc never configures the interface. */
    {
        char *ifargs[] = {"ifconfig", "eth0", "up", NULL};
        char *dhargs[] = {"udhcpc", "-i", "eth0", "-n", "-q", "-t", "10",
                          "-T", "2", "-s", "/hubvm-stubs/udhcpc.script", NULL};
        run_applet("/bin/ifconfig", ifargs);
        run_applet("/bin/udhcpc", dhargs);
    }

    if (have_unionfs) {
        if (mount("/proc", "/newroot/proc", NULL, MS_MOVE, NULL) < 0)
            logmsg("hubvm: move /proc -> /newroot/proc failed: %s", strerror(errno));
        if (mount("/sys", "/newroot/sys", NULL, MS_MOVE, NULL) < 0)
            logmsg("hubvm: move /sys -> /newroot/sys failed: %s", strerror(errno));
    }

    if (chdir("/newroot") < 0)
        drop_to_shell("chdir /newroot failed");
    if (chroot(".") < 0)
        drop_to_shell("chroot failed");
    if (chdir("/") < 0)
        drop_to_shell("chdir / failed");

    if (debug_shell) {
        logmsg("hubvm: hubvm_debugshell; shell in the merged root");
        char *args[] = {"/bin/sh", NULL};
        char *env[] = {"PATH=/bin:/sbin:/usr/bin:/usr/sbin", NULL};
        execve("/bin/sh", args, env);
        logmsg("hubvm: exec /bin/sh failed: %s", strerror(errno));
        for (;;) pause();
    }

    logmsg("hubvm: exec stock /sbin/init");
    {
        char *args[] = {"/sbin/init", NULL};
        char *env[] = {"PATH=/bin:/sbin:/usr/bin:/usr/sbin", NULL};
        execve("/sbin/init", args, env);
        logmsg("hubvm: exec /sbin/init failed: %s; shell in the merged root",
               strerror(errno));
        char *sargs[] = {"/bin/sh", NULL};
        execve("/bin/sh", sargs, env);
        for (;;) pause();
    }
    return 0;
}
