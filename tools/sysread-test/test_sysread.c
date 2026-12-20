/*
 * The direct log reads (webui/sysread.c) against fixtures: the RAM sections
 * keep their headers and newest-25-lines shape, the syslog section keeps the
 * #194 filter (codex/mqtt in, connect.statedigest?get poll noise out), and the
 * breadcrumb is read, never written.
 *
 * The log paths are compile-time macros, so this builds with -D overrides that
 * point them at a temp directory; a stub `logread` on PATH stands in for the
 * hub's syslog ring.
 */

#include "sysread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;

static void check(const char *name, int ok) {
    if (!ok) {
        printf("FAIL  %s\n", name);
        failures++;
    }
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

int main(void) {
    static char out[65536];
    const char *dir = getenv("SYSREAD_TEST_DIR");
    char path[512], stub_dir[512], stub[600];

    if (!dir || !dir[0]) {
        printf("FAIL  SYSREAD_TEST_DIR is not set\n");
        return 1;
    }

    /* 40 numbered lines: only the newest 25 may come back, in order. */
    {
        char text[4096];
        int i;
        text[0] = 0;
        for (i = 1; i <= 40; i++) {
            char line[64];
            snprintf(line, sizeof(line), "line %d\n", i);
            strncat(text, line, sizeof(text) - strlen(text) - 1);
        }
        snprintf(path, sizeof(path), "%s/init.log", dir);
        write_file(path, text);
        out[0] = 0;
        sys_log_tail(path, 25, out, sizeof(out));
        check("the tail keeps 25 lines", strstr(out, "line 16\n") != NULL);
        check("the tail drops older lines", strstr(out, "line 15\n") == NULL);
        check("the tail ends with the newest line", strstr(out, "line 40\n") != NULL);
    }

    /* A log with no trailing newline still ends in one, like awk's print. */
    snprintf(path, sizeof(path), "%s/init.log", dir);
    write_file(path, "one\ntwo");
    out[0] = 0;
    sys_log_tail(path, 25, out, sizeof(out));
    check("a partial last line is kept", strcmp(out, "one\ntwo\n") == 0);

    /* A missing log is empty, not an error. */
    snprintf(path, sizeof(path), "%s/missing.log", dir);
    out[0] = 0;
    check("a missing log reads as empty", sys_log_tail(path, 25, out, sizeof(out)) == 0 && out[0] == 0);

    /* The syslog section: codex/mqtt in, statedigest poll noise out. */
    snprintf(stub_dir, sizeof(stub_dir), "%s/bin", dir);
    mkdir(stub_dir, 0755);
    snprintf(stub, sizeof(stub), "%s/logread", stub_dir);
    write_file(stub,
        "#!/bin/sh\n"
        "cat <<'EOF'\n"
        "Nov 18 15:18:01 luaworks[247]: codexactivity: committed ActivityList\n"
        "Nov 18 15:18:05 luaworks[247]: codexmqtt: connected to broker\n"
        "Nov 18 15:18:09 luaworks[247]: cs.c.engine: [ cmd: harmony.engine?startactivity ] [ errorCode: 200 ]\n"
        "Nov 18 15:20:10 luaworks[247]: cs.c.engine: [ id: codex-1 ] [ cmd: connect.statedigest?get ]\n"
        "Nov 18 15:20:11 luaworks[247]: something unrelated\n"
        "EOF\n");
    chmod(stub, 0755);
    {
        char env_path[1024];
        const char *old = getenv("PATH");
        snprintf(env_path, sizeof(env_path), "PATH=%s:%s", stub_dir, old ? old : "/usr/bin:/bin");
        putenv(env_path);
    }
    out[0] = 0;
    sys_ram_log_sections(out, sizeof(out));
    check("the startup section header is kept",
        strstr(out, "--- startup log (newest lines) ---") != NULL);
    check("the syslog section header is kept",
        strstr(out, "--- local service syslog (newest lines) ---") != NULL);
    check("codex lines are kept", strstr(out, "codexactivity: committed ActivityList") != NULL);
    check("mqtt lines are kept", strstr(out, "codexmqtt: connected to broker") != NULL);
    check("state-digest poll noise is dropped", strstr(out, "connect.statedigest?get") == NULL);
    check("unrelated lines are dropped", strstr(out, "something unrelated") == NULL);

    if (failures) {
        printf("%d sysread check(s) failed\n", failures);
        return 1;
    }
    printf("PASS  direct log reads keep their sections and the #194 syslog filter\n");
    return 0;
}
