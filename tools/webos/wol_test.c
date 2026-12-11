/* Unit tests for the webOS plugin worker: MAC validation, the pointer
 * socketPath SSRF guard, discrete PowerOn honesty, and that Wake-on-LAN is
 * *requested from the hub* (system.wol) rather than sent by the worker.
 *
 * Includes payload/source/webos_worker.c. The worker is unprivileged and sends
 * no packet itself, so nothing here touches the network; the magic packet and
 * the interface rules are the hub broker's and are tested by
 * tools/plugins/broker_test.c.
 *
 * Run via: sh tools/webos/wol_test.sh
 */
#define main webos_worker_main
#include "../../payload/source/webos_worker.c"
#undef main

static int fails;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); fails++; } \
	else { printf("ok: %s\n", msg); } \
} while (0)

/* The frames the worker queued for the hub, as text, oldest first. */
static int frame_count(void) {
	int n = 0;
	size_t off = out_off;
	while (off + 4 <= out_n) {
		uint32_t len = ((uint32_t)out_buf[off] << 24) | ((uint32_t)out_buf[off + 1] << 16) |
		               ((uint32_t)out_buf[off + 2] << 8) | out_buf[off + 3];
		off += 4 + len;
		n++;
	}
	return n;
}

static int queued_contains(const char *needle) {
	size_t off = out_off;
	while (off + 4 <= out_n) {
		uint32_t len = ((uint32_t)out_buf[off] << 24) | ((uint32_t)out_buf[off + 1] << 16) |
		               ((uint32_t)out_buf[off + 2] << 8) | out_buf[off + 3];
		char *frame = malloc(len + 1);
		memcpy(frame, out_buf + off + 4, len);
		frame[len] = 0;
		int hit = strstr(frame, needle) != NULL;
		free(frame);
		if (hit) return 1;
		off += 4 + len;
	}
	return 0;
}

int main(void) {
	/* 1. MAC normalization & validation */
	char norm[18];
	CHECK(normalize_mac("aa:bb:cc:11:22:33", norm) == 0 && !strcmp(norm, "AA:BB:CC:11:22:33"), "colon MAC");
	CHECK(normalize_mac("aa-bb-cc-11-22-33", norm) == 0 && !strcmp(norm, "AA:BB:CC:11:22:33"), "dash MAC");
	CHECK(normalize_mac("aabbcc112233", norm) == 0 && !strcmp(norm, "AA:BB:CC:11:22:33"), "bare hex MAC");
	CHECK(normalize_mac("", norm) == 0 && norm[0] == 0, "empty MAC allowed (optional)");
	CHECK(normalize_mac("00:00:00:00:00:00", norm) < 0, "all-zero MAC rejected");
	CHECK(normalize_mac("FF:FF:FF:FF:FF:FF", norm) < 0, "broadcast MAC rejected");
	CHECK(normalize_mac("AA:BB-CC:11:22:33", norm) < 0, "mixed separators rejected");
	CHECK(normalize_mac("GG:BB:CC:11:22:33", norm) < 0, "non-hex MAC rejected");

	/* 2. Pointer socketPath SSRF guard */
	int use_tls = 0, port = 0;
	char path[128];
	CHECK(parse_pointer_url("wss://192.168.1.40:3001/resources/abc/netinput.pointer.sock",
	                        "192.168.1.40", &use_tls, &port, path, sizeof path) == 0 &&
	      use_tls == 1 && port == 3001 && !strcmp(path, "/resources/abc/netinput.pointer.sock"),
	      "valid wss pointer URL");
	CHECK(parse_pointer_url("ws://192.168.1.40:3000/resources/abc/netinput.pointer.sock",
	                        "192.168.1.40", &use_tls, &port, path, sizeof path) == 0 &&
	      use_tls == 0 && port == 3000,
	      "valid ws pointer URL");
	CHECK(parse_pointer_url("wss://127.0.0.1:3001/resources/abc/netinput.pointer.sock",
	                        "192.168.1.40", &use_tls, &port, path, sizeof path) < 0,
	      "rejects SSRF pointer URL to 127.0.0.1");
	CHECK(parse_pointer_url("ws://192.168.1.99:3000/resources/abc/netinput.pointer.sock",
	                        "192.168.1.40", &use_tls, &port, path, sizeof path) < 0,
	      "rejects pointer URL to different LAN IP");
	CHECK(parse_pointer_url("http://192.168.1.40:3000/foo",
	                        "192.168.1.40", &use_tls, &port, path, sizeof path) < 0,
	      "rejects non-WebSocket scheme");

	/* 3. Wake-on-LAN is a request to the hub, with the normalized MAC of the
	 * configured TV and nothing else. */
	minor_ver = 1;
	CHECK(send_wol("aa-bb-cc-11-22-33") == 1, "send_wol accepts a valid MAC");
	CHECK(frame_count() == 1 && queued_contains("\"method\":\"system.wol\"") &&
	      queued_contains("\"mac\":\"AA:BB:CC:11:22:33\""), "one system.wol request, MAC normalized");
	CHECK(send_wol("not-a-mac") == 0 && frame_count() == 1, "an invalid MAC queues nothing");
	CHECK(send_wol("") == 0 && frame_count() == 1, "an empty MAC queues nothing");
	out_n = out_off = 0;
	memset(calls, 0, sizeof calls);
	minor_ver = 0;
	CHECK(send_wol("AA:BB:CC:11:22:33") == 1 && frame_count() == 0,
	      "a minor-0 hub has no broker: nothing is queued, and nothing is sent by the worker");
	minor_ver = 1;

	/* 4. Discrete PowerOn honesty: refuses without MAC, requests WoL with MAC */
	struct tv t;
	memset(&t, 0, sizeof t);
	t.used = 1;
	snprintf(t.id, sizeof t.id, "webos12345678");
	snprintf(t.name, sizeof t.name, "Living Room LG");
	char err[160] = "";
	CHECK(tv_execute_cmd(&t, "PowerOn", err, sizeof err) < 0 && strstr(err, "MAC") != NULL,
	      "PowerOn refused cleanly when MAC is missing");
	CHECK(frame_count() == 0, "no WoL request when MAC is missing");

	snprintf(t.mac, sizeof t.mac, "AA:BB:CC:11:22:33");
	err[0] = 0;
	CHECK(tv_execute_cmd(&t, "PowerOn", err, sizeof err) == 0, "PowerOn succeeds via WoL when MAC is configured");
	CHECK(frame_count() == 1 && queued_contains("AA:BB:CC:11:22:33"), "WoL requested for the configured TV MAC");

	/* 5. No secret ever appears in what the worker queues for the hub: the
	 * state event carries no client-key. */
	snprintf(t.client_key, sizeof t.client_key, "super-secret-client-key");
	memcpy(&tvs[0], &t, sizeof t);
	out_n = out_off = 0;
	ready_sent = 1;
	emit_states(now_ms() + 1000);
	CHECK(frame_count() == 1 && queued_contains("\"event\":\"state.changed\""), "a state.changed event is emitted");
	CHECK(!queued_contains("super-secret-client-key"), "the event carries no client-key");

	if (fails) {
		fprintf(stderr, "webos wol_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("webos wol_test: ALL CHECKS PASSED\n");
	return 0;
}
