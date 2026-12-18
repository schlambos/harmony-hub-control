#include "config_paths.h"
#include "assets.h"
#include "http.h"

#include "activity_ui_assets.h"
#include "harmony_shell_assets.h"
#include "remote_skin_jpg.h"

/* Production shell: the index.html tools/package_harmony_shell.sh generates,
 * served whole. It carries no remote photo; REMOTE_SKIN_JPG_B64 is the
 * legacy page's alone. The five arrays are gzip-9 streams, so every one goes
 * out through send_embedded_asset, which sends them with
 * Content-Encoding: gzip to a request that asks for it. */
void render_harmony_shell(int fd, const struct request *req) {
    send_embedded_asset(fd, req, harmony_index, harmony_index_len, "text/html; charset=utf-8");
}


void send_harmony_shell_css(int fd, const struct request *req) {
    send_embedded_asset(fd, req, harmony_shell_css, harmony_shell_css_len, "text/css; charset=utf-8");
}

void send_harmony_shell_js(int fd, const struct request *req) {
    send_embedded_asset(fd, req, harmony_shell_js, harmony_shell_js_len, "application/javascript; charset=utf-8");
}

void send_activity_ui_css(int fd, const struct request *req) {
    send_embedded_asset(fd, req, activity_ui_css, activity_ui_css_len, "text/css; charset=utf-8");
}

void send_activity_ui_js(int fd, const struct request *req) {
    send_embedded_asset(fd, req, activity_ui_js, activity_ui_js_len, "application/javascript; charset=utf-8");
}

void write_remote_skin_jpg_b64(FILE *f) {
    fputs(REMOTE_SKIN_JPG_B64, f);
}
