// SPDX-License-Identifier: GPL-2.0
#include "nolibc.h"
#include <linux/sched.h>

int main(int argc, char **argv, char **envp)
{
	if (argc != 3) {
		fprintf(stderr, "usage: k6-stage /path/to/stage-module-set.sh /path/to/set\n");
		return 2;
	}
	/* The staging mount goes away with this namespace even on SIGKILL. */
	if (my_syscall1(__NR_unshare, CLONE_NEWNS) < 0 ||
	    mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0) {
		fprintf(stderr, "cannot create a private mount namespace for staging\n");
		return 1;
	}
	argv[0] = "/bin/sh";
	execve(argv[0], argv, envp);
	fprintf(stderr, "cannot start /bin/sh for staging\n");
	return 1;
}
