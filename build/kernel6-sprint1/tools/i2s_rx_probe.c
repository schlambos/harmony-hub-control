// SPDX-License-Identifier: GPL-2.0
// Hub hardware check for /dev/i2s receive (the IR learning sensor), written for the Hub 2
// validation of the 6.18 harmony_i2s driver (2026-12-06). It reads the way stock hal's learn
// thread does: it asks for 192 bytes with a 768-byte buffer, after hal's open-time ioctls and,
// optionally, hal's clock ioctl. Every buffer read goes to the output file; 0xff bytes are idle.
//
// Build (static, in the build image):
//   mips-linux-gnu-gcc -O2 -static -o i2s_rx_probe tools/i2s_rx_probe.c
// Run on the hub, from RAM (/var/volatile), while someone presses a remote's button about 5 cm
// above the TOP of the hub (on Hub 2 the sensor did not see a remote aimed at the front or back):
//   i2s_rx_probe 10 192 0x258000 /var/volatile/rx.bin   # hal's learn clock (1500 ns, raw divider)
//   tr -d '\377' < /var/volatile/rx.bin | wc -c         # > 0: the sensor saw the remote
// usage: i2s_rx_probe <seconds> <request-bytes> <bclk-ns | 0xDIVIDER | 0> <out-file> [nosetup]
//   bclk-ns 0 leaves the clock alone; "nosetup" skips hal's open-time ioctls.
// stock hal holds /dev/i2s open for writing only, so this can run next to it; it fails with
// EBUSY while hal itself is capturing (ir.cap, ir.loopback).
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	static unsigned char buf[768 * 8];
	int secs = argc > 1 ? atoi(argv[1]) : 4, req = argc > 2 ? atoi(argv[2]) : 192;
	int ns = argc > 3 ? atoi(argv[3]) : 1500;
	const char *out = argc > 4 ? argv[4] : "/var/volatile/rx.bin";
	int fd = open("/dev/i2s", O_RDONLY), o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	long reads = 0, zero = 0, total = 0, hist[9] = {0};
	time_t end;

	if (fd < 0 || o < 0) { perror("open"); return 1; }
	/* 5th argument "nosetup": skip hal's open-time ioctls; bclk-ns 0: leave the clock alone */
	if (!(argc > 5 && !strcmp(argv[5], "nosetup")) &&
	    (ioctl(fd, 0x80044e22, 16) || ioctl(fd, 0x80044e23, 2) || ioctl(fd, 0x80044e20, 15)))
		perror("ioctl setup");
	/* hal: div = ns / 40 as 16.16 fixed point */
	/* bclk-ns given as 0x...: the raw 16.16 divider, exactly as hal logs it (ath_stereo_clk) */
	if (argc > 3 && !strncmp(argv[3], "0x", 2)) {
		if (ioctl(fd, 0x80044e21, strtoul(argv[3], NULL, 16)))
			perror("ioctl freq raw");
	} else if (ns && ioctl(fd, 0x80044e21, (unsigned long)((double)ns / 40.0 * 65536.0)))
		perror("ioctl freq");
	end = time(NULL) + secs;
	while (time(NULL) < end) {
		int n = read(fd, buf, req);

		if (n < 0) { perror("read"); break; }
		reads++;
		if (n == 0) { zero++; continue; }
		total += n;
		hist[n / 768 > 8 ? 8 : n / 768]++;
		if (write(o, buf, n) != n) { perror("write"); break; }
	}
	printf("reads=%ld zero=%ld bytes=%ld per-read-buffers:", reads, zero, total);
	for (int i = 0; i < 9; i++) if (hist[i]) printf(" %dx768:%ld", i, hist[i]);
	printf("\n");
	return 0;
}
