#include "config_paths.h"
#include "engine.h"
#include "http.h"
#include "json.h"
#include "routes_bt.h"
#include "routes_remotes.h"
#include "semjson.h"
#include "sysconfig.h"

static int touch_probe_hosts_case(const char *name, const char *current, int enabled, const char *expected) {
    char out[512];
    int len = touch_probe_hosts_text(current, enabled, out, sizeof(out));
    if (len < 0 || strcmp(out, expected) != 0) {
        fprintf(stderr, "FAIL Touch sync probe hosts: %s\n  got: %s\n", name, len < 0 ? "(overflow)" : out);
        return 1;
    }
    return 0;
}

static int semantic_test_case(
    const char *name,
    const char *left,
    const char *right,
    int expected
) {
    int actual = json_semantically_matches(
        left, strlen(left), right, strlen(right));
    if (actual != expected) {
        fprintf(stderr, "FAIL %s: expected %d, got %d\n",
            name, expected, actual);
        return 1;
    }
    return 0;
}

/* Remote images: the plain-string scanner the batch upload walks with, and
   PNG staging at an exact size or any size up to 512x512. */
static int remote_images_cases(void) {
    const char *obj = "{\"name\":\"ci_ab-01\",\"image\":\"data:image/png;base64,QUJD\",\"esc\":\"a\\\"b\"}";
    const char *end = obj + strlen(obj);
    const char *v = NULL, *v_end = NULL;
    char dir[] = "/tmp/codex-images-XXXXXX", path[96], msg[256];
    int failures = 0;
    if (!json_plain_string_in(obj, end, "name", &v, &v_end) || v_end - v != 8 || strncmp(v, "ci_ab-01", 8) != 0) {
        fputs("FAIL remote images: name is read from an array object\n", stderr);
        failures++;
    }
    if (!json_plain_string_in(obj, end, "image", &v, &v_end) || strncmp(v, "data:image/png;base64,QUJD", 26) != 0) {
        fputs("FAIL remote images: image is read as a data URL\n", stderr);
        failures++;
    }
    if (json_plain_string_in(obj, end, "esc", &v, &v_end) || json_plain_string_in(obj, end, "missing", &v, &v_end) ||
            json_plain_string_in(obj, obj + 10, "image", &v, &v_end)) {
        fputs("FAIL remote images: escaped, missing or out-of-range values are refused\n", stderr);
        failures++;
    }
    if (!mkdtemp(dir)) {
        fputs("FAIL remote images: no temporary directory\n", stderr);
        return failures + 1;
    }
    snprintf(path, sizeof(path), "%s/p.png", dir);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAAEYAAABGCAYAAAA=", 70, 70, path, "icon", msg, sizeof(msg)) != 0 ||
            access(path, F_OK) != 0) {
        fprintf(stderr, "FAIL remote images: a 70x70 icon is staged (%s)\n", msg);
        failures++;
    }
    unlink(path);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAACMAAAAjCAYAAAA=", 70, 70, path, "icon", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "must be 70x70")) {
        fputs("FAIL remote images: a wrong icon size is refused\n", stderr);
        failures++;
    }
    if (stage_png_text("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAADYAAAAyCAYAAAA=", 0, 0, path, "logo",
            msg, sizeof(msg)) != 0) {
        fprintf(stderr, "FAIL remote images: a 54x50 logo is staged at any size (%s)\n", msg);
        failures++;
    }
    unlink(path);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAAlgAAABGCAYAAAA=", 0, 0, path, "logo", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "at most 512x512")) {
        fputs("FAIL remote images: an image over 512 a side is refused\n", stderr);
        failures++;
    }
    if (stage_png_text("R0lGODlheHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4", 0, 0, path, "logo", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "isn't a PNG") || stage_png_text("", 0, 0, path, "logo", msg, sizeof(msg)) == 0) {
        fputs("FAIL remote images: not a PNG, or nothing, is refused\n", stderr);
        failures++;
    }
    unlink(path);
    rmdir(dir);
    return failures;
}

/* Favorite channels: the device id check and the request a POST becomes. */
static int favorites_cases(void) {
    char out[1024], small[64], msg[256];
    const char *body =
        "{\"logos\":[\"QUJD\"],\"etag\":\"\\\"e-1\\\"\",\"deviceId\":\"555\","
        "\"positions\":[{\"number\":\"2\",\"name\":\"a \\\"b\\\" ] }\",\"logo\":0},{\"number\":\"3\",\"name\":\"c\"}]}";
    const char *want =
        "{\"id\":\"r1\",\"op\":\"CommitFavorites\",\"deviceId\":\"555\",\"etag\":\"\\\"e-1\\\"\","
        "\"logoFiles\":[\"/var/volatile/codex-favorite-logo-7-0.png\",\"/var/volatile/codex-favorite-logo-7-1.png\"],"
        "\"positions\":[{\"number\":\"2\",\"name\":\"a \\\"b\\\" ] }\",\"logo\":0},{\"number\":\"3\",\"name\":\"c\"}]}";
    int failures = 0, n;
    if (!favorites_device_ok("555") || !favorites_device_ok("123456789012") || favorites_device_ok("") ||
            favorites_device_ok("1234567890123") || favorites_device_ok("5a") || favorites_device_ok("../5") ||
            favorites_device_ok(NULL)) {
        fputs("FAIL favorites: device ids are 1 to 12 digits\n", stderr);
        failures++;
    }
    n = favorites_commit_request(body, "r1", 7L, 2, out, sizeof(out), msg, sizeof(msg));
    if (n != (int)strlen(want) || strcmp(out, want) != 0) {
        fprintf(stderr, "FAIL favorites: the request keeps etag and positions as sent (%s)\n", out);
        failures++;
    }
    n = favorites_commit_request("{\"deviceId\":\"555\",\"positions\":[]}", "r2", 7L, 0,
        out, sizeof(out), msg, sizeof(msg));
    if (n < 0 || strcmp(out, "{\"id\":\"r2\",\"op\":\"CommitFavorites\",\"deviceId\":\"555\","
            "\"logoFiles\":[],\"positions\":[]}") != 0) {
        fprintf(stderr, "FAIL favorites: no etag and no favorites is a request too (%s)\n", out);
        failures++;
    }
    if (favorites_commit_request("{\"deviceId\":555,\"positions\":[]}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"5x\",\"positions\":[]}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\"}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"positions\":{}}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"positions\":[{\"name\":\"x\"}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"etag\":\"open,\\\"positions\\\":[]}", "r",
                7L, 0, out, sizeof(out), msg, sizeof(msg)) != -1) {
        fputs("FAIL favorites: a bad device id, missing, odd or unfinished positions are refused\n", stderr);
        failures++;
    }
    if (favorites_commit_request(body, "r1", 7L, 2, small, sizeof(small), msg, sizeof(msg)) != -1) {
        fputs("FAIL favorites: a request that doesn't fit is refused\n", stderr);
        failures++;
    }
    if (!path_is("/api/favorites?deviceId=5", "/api/favorites") || path_is("/api/favoritesX", "/api/favorites")) {
        fputs("FAIL favorites: route matching\n", stderr);
        failures++;
    }
    return failures;
}

int main(void) {
    const char *ordered =
        "{\"b\":[1,{\"path\":\"a\\/b\",\"face\":\"\\uD83D\\uDE00\"}],"
        "\"a\":1,\"enabled\":true,\"empty\":null}";
    const char *reordered =
        "{\"empty\":null,\"enabled\":true,\"a\":1.0,"
        "\"b\":[1.0,{\"face\":\"\xf0\x9f\x98\x80\",\"path\":\"a/b\"}]}";
    int failures = 0;
    failures += semantic_test_case(
        "object order, escapes, unicode, and number form",
        ordered, reordered, 1);
    failures += semantic_test_case(
        "array order remains significant",
        "{\"items\":[1,2,3]}", "{\"items\":[3,2,1]}", 0);
    failures += semantic_test_case(
        "different nested value",
        "{\"item\":{\"value\":1}}", "{\"item\":{\"value\":2}}", 0);
    failures += semantic_test_case(
        "invalid JSON is not equal",
        "{\"item\":1}", "{\"item\":1", 0);
    if (!is_resource_backup_name("20260726_224354") ||
        is_resource_backup_name("settings_20260726_224354") ||
        is_resource_backup_name("20260726-224354")) {
        fputs("FAIL resource backup retention name filter\n", stderr);
        failures++;
    }
    if (bt_native_code("{\"id\":1,\"code\":200,\"connected\":false}") != 200 ||
        !bt_native_reply_ok("{\"id\":1,\"code\":200}") ||
        bt_native_reply_ok("{\"id\":1,\"code\":505}") ||
        bt_native_code("{\"id\":1}") != -1) {
        fputs("FAIL Bluetooth native response validation\n", stderr);
        failures++;
    }
    {
        char addr[32];
        if (extract_bt_addr_from_text(
                "Connections:\n< ACL 00:00:00:00:00:00 handle 0", addr, sizeof(addr)) ||
            !extract_bt_addr_from_text(
                "Connections:\n< ACL 00:04:4B:72:67:03 handle 1", addr, sizeof(addr)) ||
            strcmp(addr, "00:04:4B:72:67:03") != 0) {
            fputs("FAIL Bluetooth placeholder address filtering\n", stderr);
            failures++;
        }
    }
    {
        const char *stock = "127.0.0.1\tlocalhost.localdomain\t\tlocalhost\n";
        const char *probe = TOUCH_PROBE_LINE "\n";
        char with[256], other[256], out[64];
        snprintf(with, sizeof(with), "%s%s", stock, probe);
        snprintf(other, sizeof(other), "%s%s10.0.0.5\tnas\n", stock, probe);
        failures += touch_probe_hosts_case("adds the line when enabled", stock, 1, with);
        failures += touch_probe_hosts_case("adding twice is a no-op", with, 1, with);
        failures += touch_probe_hosts_case("removes the line when disabled", with, 0, stock);
        failures += touch_probe_hosts_case("leaves a stock file alone when disabled", stock, 0, stock);
        failures += touch_probe_hosts_case("keeps other lines and moves ours last", other, 1,
            "127.0.0.1\tlocalhost.localdomain\t\tlocalhost\n10.0.0.5\tnas\n" TOUCH_PROBE_LINE "\n");
        failures += touch_probe_hosts_case("ends an unterminated last line",
            "127.0.0.1\tlocalhost", 0, "127.0.0.1\tlocalhost\n");
        if (touch_probe_hosts_text(stock, 1, out, sizeof(out)) != -1) {
            fputs("FAIL Touch sync probe hosts: overflow is refused\n", stderr);
            failures++;
        }
    }
    failures += remote_images_cases();
    failures += favorites_cases();
    if (!path_is("/api/remote-images", "/api/remote-images") ||
            !path_is("/api/remote-images?offset=3", "/api/remote-images") ||
            !path_is("/api/remote-images/image?name=x", "/api/remote-images/image") ||
            !path_is("/api/remote-images/image", "/api/remote-images/image") ||
            path_is("/api/remote-imagesX", "/api/remote-images") ||
            path_is("/api/remote-images/image", "/api/remote-images") ||
            path_is("/api/remote-images/images", "/api/remote-images/image") ||
            path_is("/api/remote-image", "/api/remote-images")) {
        fputs("FAIL remote images: route matching\n", stderr);
        failures++;
    }
    if (failures) return 1;
    puts("PASS semantic JSON, resource backup, Bluetooth native response, Touch sync probe hosts, remote images, favorites and route matching validation");
    return 0;
}
