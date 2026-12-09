// SPDX-License-Identifier: GPL-2.0
// Minimal read-only HCI monitor (Linux HCI_CHANNEL_MONITOR, what btmon uses) for Hub tests: the
// hub has no hcidump/btmon. Build: mips-linux-gnu-gcc -O2 -static -o hcimon tools/hcimon.c
// Prints every HCI command and command-complete/status event with a timestamp; for Write Scan
// Enable (0x0c1a) and Write Class (0x0c24) it prints the parameter bytes.
// usage: hcimon <seconds>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_HCI 1
#define HCI_DEV_NONE 0xffff
#define HCI_CHANNEL_MONITOR 2

struct sockaddr_hci { unsigned short family, dev, channel; };

int main(int argc, char **argv)
{
	int secs = argc > 1 ? atoi(argv[1]) : 20;
	int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
	struct sockaddr_hci a = { AF_BLUETOOTH, HCI_DEV_NONE, HCI_CHANNEL_MONITOR };
	unsigned char buf[1100];
	struct timeval tv = { 1, 0 };
	time_t end = time(NULL) + secs;

	if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { perror("monitor"); return 1; }
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	while (time(NULL) < end) {
		int n = read(fd, buf, sizeof(buf)), op, idx, len, i;
		struct timeval now;
		unsigned char *p;

		if (n < 6)
			continue;
		gettimeofday(&now, NULL);
		op = buf[0] | buf[1] << 8;	/* monitor header: opcode, index, len (little endian) */
		idx = buf[2] | buf[3] << 8;
		len = buf[4] | buf[5] << 8;
		p = buf + 6;
		if (op == 2 && len >= 3) {	/* command */
			int cmd = p[0] | p[1] << 8;
			printf("%ld.%03ld hci%d CMD 0x%04x plen %d:", (long)now.tv_sec % 1000, (long)now.tv_usec / 1000, idx, cmd, p[2]);
			for (i = 0; i < p[2] && i < 16; i++)
				printf(" %02x", p[3 + i]);
			printf("\n");
		} else if (op == 3 && len >= 2) {	/* event */
			if (p[0] == 0x0e && len >= 6)	/* command complete: ncmd, opcode, status */
				printf("%ld.%03ld hci%d EVT complete 0x%04x status %02x\n", (long)now.tv_sec % 1000,
				       (long)now.tv_usec / 1000, idx, p[3] | p[4] << 8, p[5]);
			else if (p[0] == 0x0f && len >= 6)	/* command status */
				printf("%ld.%03ld hci%d EVT status 0x%04x status %02x\n", (long)now.tv_sec % 1000,
				       (long)now.tv_usec / 1000, idx, p[4] | p[5] << 8, p[2]);
			else
				printf("%ld.%03ld hci%d EVT 0x%02x\n", (long)now.tv_sec % 1000, (long)now.tv_usec / 1000, idx, p[0]);
		} else if (op == 0 || op == 1 || op == 12 || op == 13 || op == 14 || op == 15) {
			/* new/del index, open/close index, control channel: note only */
			printf("%ld.%03ld mon op %d idx %d len %d\n", (long)now.tv_sec % 1000, (long)now.tv_usec / 1000, op, idx, len);
		}
		fflush(stdout);
	}
	return 0;
}
