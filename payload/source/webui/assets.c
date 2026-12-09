#include "activity_ui_assets.h"
#include "harmony_shell_assets.h"
#include "remote_skin_jpg.h"

/* Production shell: the index.html tools/package_harmony_shell.sh generates,
 * served whole. It carries no remote photo; REMOTE_SKIN_JPG_B64 is the
 * legacy page's alone. */
static void render_harmony_shell(int fd) {
    FILE *f = fdopen(dup(fd), "w");
    if (!f) return;
    fputs("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
          "Cache-Control: no-store\r\nConnection: close\r\n\r\n", f);
    fputs((const char *)harmony_index, f);
    fclose(f);
}

