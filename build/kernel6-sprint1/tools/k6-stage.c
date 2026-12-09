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
	/* Stock 2.6.31 has no /proc/self/ns/mnt for the script to compare (Sprint 2, A4):
	 * prove the namespace it just made with a marker instead. */
	{
		static char *stage_env[64];
		static char marker[] = "K6_STAGE_NS=1";
		int i;

		for (i = 0; envp[i] && i < 62; i++)
			stage_env[i] = envp[i];
		stage_env[i++] = marker;
		stage_env[i] = NULL;
		envp = stage_env;
	}
	argv[0] = "/bin/sh";
	execve(argv[0], argv, envp);
	fprintf(stderr, "cannot start /bin/sh for staging\n");
	return 1;
}
