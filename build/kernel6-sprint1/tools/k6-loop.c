// SPDX-License-Identifier: GPL-2.0
/* Attach a verified SquashFS pack file to a free loop device, or release one.
 *
 * The hub's BusyBox has no losetup, so usb_port_service.sh uses this to mount a dongle
 * pack read-only by loop AFTER the pack's SHA-256 matched the ID compiled into the
 * running image. It is a thin ioctl wrapper: it never verifies anything itself.
 *
 *   k6-loop attach FILE      prints the loop device it attached (e.g. /dev/loop0)
 *   k6-loop detach /dev/loopN
 */
#include "nolibc.h"

/* linux/loop.h values (stable uapi); the toolchain sysroot has no loop.h. */
#define K6_LOOP_SET_FD 0x4C00
#define K6_LOOP_CLR_FD 0x4C01
#define K6_LOOP_CTL_GET_FREE 0x4C82

static int attach(const char *path)
{
	char device[32];
	int ctl, file, loop, index;

	ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
	if (ctl < 0) {
		fprintf(stderr, "k6-loop: cannot open /dev/loop-control\n");
		return 1;
	}
	index = ioctl(ctl, K6_LOOP_CTL_GET_FREE, 0);
	close(ctl);
	if (index < 0) {
		fprintf(stderr, "k6-loop: no free loop device\n");
		return 1;
	}
	snprintf(device, sizeof(device), "/dev/loop%d", index);
	file = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (file < 0) {
		fprintf(stderr, "k6-loop: cannot open %s\n", path);
		return 1;
	}
	loop = open(device, O_RDONLY | O_CLOEXEC);
	if (loop < 0 || ioctl(loop, K6_LOOP_SET_FD, file) < 0) {
		fprintf(stderr, "k6-loop: cannot attach %s to %s\n", path, device);
		if (loop >= 0)
			close(loop);
		close(file);
		return 1;
	}
	close(file);	/* the loop device holds its own reference to the file */
	close(loop);
	printf("%s\n", device);
	return 0;
}

static int detach(const char *device)
{
	int loop = open(device, O_RDONLY | O_CLOEXEC);

	if (loop < 0) {
		fprintf(stderr, "k6-loop: cannot open %s\n", device);
		return 1;
	}
	if (ioctl(loop, K6_LOOP_CLR_FD, 0) < 0) {
		fprintf(stderr, "k6-loop: cannot release %s\n", device);
		close(loop);
		return 1;
	}
	close(loop);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "attach"))
		return attach(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "detach"))
		return detach(argv[2]);
	fprintf(stderr, "usage: k6-loop attach FILE | k6-loop detach /dev/loopN\n");
	return 2;
}
