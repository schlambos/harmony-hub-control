#ifndef WEBUI_SYSREAD_H
#define WEBUI_SYSREAD_H

/*
 * Direct reads for what used to be BusyBox shell-outs (§2.5 of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md): uname, /proc/meminfo, mount, ps,
 * ifconfig, the log tails and the backup copy/date work, plus an in-tree MD5.
 * Every function writes a NUL-terminated string into out and returns 0, or
 * leaves out empty and returns -1.
 */

#include <stddef.h>

int sys_uname_text(char *out, size_t outlen);
int sys_meminfo_text(char *out, size_t outlen);
int sys_mounts_text(char *out, size_t outlen);
int sys_processes_text(char *out, size_t outlen);
/* 1 when the hub's engine (/usr/bin/lua main.lua) is a running process, 0 when it
 * is not, -1 when it cannot be told (no /proc, or a host without /usr/bin/lua). */
int sys_engine_running(void);
/* Whether a /proc/<pid>/cmdline of n bytes is the engine's (NUL-separated). */
int sys_cmdline_is_engine(const char *line, size_t n);
int sys_ifconfig_text(const char *ifname, char *out, size_t outlen);

/* The System panel's one block: the same sections, in the same order and
   with the same blank lines the shell produced. */
int sys_info_text(char *out, size_t outlen);

/* The newest `lines` lines of a file, read in bounded chunks from the end. */
int sys_log_tail(const char *path, int lines, char *out, size_t outlen);

/* SYSTEM_RAM_LOG_SECTIONS and SYSTEM_BREADCRUMB_SECTION, without awk. */
int sys_ram_log_sections(char *out, size_t outlen);
int sys_breadcrumb_section(char *out, size_t outlen);

/* date +%Y%m%d_%H%M%S, the backup folder stamp. */
int sys_backup_stamp(char *out, size_t outlen);

/* cp: a missing source is skipped, like `cp ... 2>/dev/null`. */
int sys_copy_file(const char *src, const char *dst);

/* Our own MD5 (RFC 1321): no third-party code, no BusyBox md5sum. */
int md5_buffer_hex(const unsigned char *data, size_t len, char *out, size_t outlen);
int md5_file_hex(const char *path, char *out, size_t outlen);

#endif /* WEBUI_SYSREAD_H */
