import { describe, it } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";

const REPO_ROOT = path.resolve(import.meta.dirname, "../../..");

describe("codex_webui.c XGIMI BLE wake burst (host C harness)", () => {
  it("builds exact 23-byte AD + 10-byte ScanRsp, increments counter, and enforces advertise-off", () => {
    const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "codex-xgimi-c-test-"));
    const mockHcitool = path.join(tmpDir, "mock-hcitool.sh");
    const logFile = path.join(tmpDir, "hci.log");
    const failFile = path.join(tmpDir, "fail-ocf");
    const lockFile = path.join(tmpDir, "wake.lock");
    const counterFile = path.join(tmpDir, "xgimi.counter");
    const harnessC = path.join(tmpDir, "harness.c");
    const harnessBin = path.join(tmpDir, "harness");

    fs.writeFileSync(
      mockHcitool,
      `#!/bin/sh
LOG="${logFile}"
FAIL="${failFile}"
echo "CALL $*" >> "$LOG"
OCF="$5"
if [ -f "$FAIL" ]; then
  SPEC=$(cat "$FAIL")
  case "$SPEC" in
    "exit:$OCF")
      echo "simulated hcitool failure on $OCF" >&2
      exit 1
      ;;
  esac
fi
echo "< HCI Command: ogf 0x08, ocf $OCF"
echo "> HCI Event: 0x0e plen 4"
echo "  01 05 20 00"
exit 0
`,
      { mode: 0o755 },
    );

    fs.writeFileSync(
      harnessC,
      `
#define SWITCH2_HCITOOL_PATH "${mockHcitool.replace(/\\/g, "\\\\")}"
#define SWITCH2_LOCK_FILE "${lockFile.replace(/\\/g, "\\\\")}"
#define XGIMI_WAKE_COUNTER_FILE "${counterFile.replace(/\\/g, "\\\\")}"
#define CODEX_WEBUI_NO_MAIN 1
#include "codex_webui.c"

int main(void) {
    unsigned char mac[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    unsigned char ad[31], sr[31];
    unsigned char expected_ad[23] = {
        0x02, 0x01, 0x06,
        0x13, 0xFF, 0x46, 0x00,
        0x2A,
        0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
        0xFF, 0xFF, 0xFF, 0x30, 0x43, 0x52, 0x4B, 0x54, 0x4D
    };
    unsigned char expected_sr[10] = {
        0x09, 0x09, 'X', 'G', 'I', 'M', 'I', ' ', 'R', 'C'
    };
    char err[256];

    xgimi_build_wake_ad_data(mac, 0x2A, ad);
    if (memcmp(ad, expected_ad, sizeof(expected_ad)) != 0) return 10;
    xgimi_build_wake_scan_rsp(sr);
    if (memcmp(sr, expected_sr, sizeof(expected_sr)) != 0) return 11;

    /* 1. Burst with auto counter (1, then 2). */
    if (xgimi_execute_wake_burst(mac, -1, 200, err, sizeof(err)) != 0) return 20;
    if (xgimi_execute_wake_burst(mac, -1, 200, err, sizeof(err)) != 0) return 21;

    /* 2. Failure on 0x000A (advertise enable) still triggers advertise-off cleanup. */
    FILE *ff = fopen("${failFile.replace(/\\/g, "\\\\")}", "w");
    if (!ff) return 30;
    fputs("exit:0x000A\\n", ff);
    fclose(ff);
    if (xgimi_execute_wake_burst(mac, 7, 200, err, sizeof(err)) == 0) return 31;
    unlink("${failFile.replace(/\\/g, "\\\\")}");

    /* 3. bt_script_starts_with_wake checks. */
    if (!bt_script_starts_with_wake("XGIMI_WAKE")) return 40;
    if (!bt_script_starts_with_wake("  xgimi_wake 1500\\nWAIT 2000")) return 41;
    if (bt_script_starts_with_wake("KEY enter")) return 42;

    return 0;
}
`,
    );

    try {
      execFileSync("cc", ["-O2", "-I", path.join(REPO_ROOT, "payload/source"), harnessC, "-o", harnessBin], {
        stdio: "pipe",
      });
      execFileSync(harnessBin, [], { stdio: "pipe" });

      const logLines = fs.readFileSync(logFile, "utf8").trim().split("\n");
      // Burst 1 (5 calls) + Burst 2 (5 calls) + Burst 3 (params, ad, sr, on-fail, off-cleanup = 5 calls) = 15 calls
      assert.equal(logLines.length, 15, `expected 15 hcitool calls, got ${logLines.length}:\n${logLines.join("\n")}`);

      // Verify Burst 1 AD data has counter=0x01 and reversed MAC 66 55 44 33 22 11
      assert.match(logLines[1], /0x0008 0x17 0x02 0x01 0x06 0x13 0xFF 0x46 0x00 0x01 0x66 0x55 0x44 0x33 0x22 0x11 0xFF 0xFF 0xFF 0x30 0x43 0x52 0x4B 0x54 0x4D/);
      // Verify Scan Response has "XGIMI RC"
      assert.match(logLines[2], /0x0009 0x0A 0x09 0x09 0x58 0x47 0x49 0x4D 0x49 0x20 0x52 0x43/);
      // Verify Burst 2 incremented counter to 0x02
      assert.match(logLines[6], /0x0008 0x17 0x02 0x01 0x06 0x13 0xFF 0x46 0x00 0x02 0x66 0x55 0x44 0x33 0x22 0x11/);
      // Verify Burst 3 cleanup called 0x000A 0x00 after 0x000A 0x01 failed
      assert.match(logLines[14], /0x000A 0x00$/);
    } finally {
      fs.rmSync(tmpDir, { recursive: true, force: true });
    }
  });
});
