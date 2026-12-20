#include "config_paths.h"
#include "assets.h"
#include "http.h"

#include "activity_ui_assets.h"
#include "harmony_shell_assets.h"
#include "remote_skin_jpg.h"

/* Production shell: the index.html tools/package_harmony_shell.sh generates,
 * served whole. It carries no remote photo; REMOTE_SKIN_JPG_B64 is the
 * legacy page's alone. */
void render_harmony_shell(int fd) {
    FILE *f = fdopen(dup(fd), "w");
    if (!f) return;
    fputs("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
          "Cache-Control: no-store\r\nConnection: close\r\n\r\n", f);
    fputs((const char *)harmony_index, f);
    fclose(f);
}


void send_harmony_shell_css(int fd) {
    send_embedded_asset(fd, harmony_shell_css, harmony_shell_css_len, "text/css; charset=utf-8");
}

void send_harmony_shell_js(int fd) {
    send_embedded_asset(fd, harmony_shell_js, harmony_shell_js_len, "application/javascript; charset=utf-8");
}

void send_activity_ui_css(int fd) {
    send_embedded_asset(fd, activity_ui_css, activity_ui_css_len, "text/css; charset=utf-8");
}

void send_activity_ui_js(int fd) {
    send_embedded_asset(fd, activity_ui_js, activity_ui_js_len, "application/javascript; charset=utf-8");
}

void write_remote_skin_jpg_b64(FILE *f) {
    fputs(REMOTE_SKIN_JPG_B64, f);
}
