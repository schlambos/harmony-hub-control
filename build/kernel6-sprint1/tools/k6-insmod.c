// SPDX-License-Identifier: GPL-2.0
/* Load one module with finit_module(2) and report the kernel's answer. */
#include "nolibc.h"

#ifndef __NR_finit_module
#define __NR_finit_module 4348	/* MIPS O32 */
#endif

int main(int argc, char **argv)
{
	int fd, ret;

	if (argc != 2) {
		fprintf(stderr, "usage: k6-insmod module.ko\n");
		return 2;
	}
	fd = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "k6-insmod: cannot open %s\n", argv[1]);
		return 1;
	}
	ret = my_syscall3(__NR_finit_module, fd, "", 0);
	close(fd);
	if (ret < 0) {
		fprintf(stderr, "k6-insmod: %s refused, error %d\n", argv[1], -ret);
		return 1;
	}
	printf("k6-insmod: %s loaded\n", argv[1]);
	return 0;
}
