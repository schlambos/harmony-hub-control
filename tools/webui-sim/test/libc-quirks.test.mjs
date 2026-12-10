import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

/* codex_webui is built with Zig 0.16's libc for MIPS, whose pipe() returns
   the first descriptor instead of 0 on success. A `pipe(...) != 0` check
   therefore fails on the hub (it broke every hold in PR #30) while passing
   every test on a Mac. */

const ROOT = join(dirname(fileURLToPath(import.meta.url)), "../../..");

function webuiSources() {
  const names = [];
  if (existsSync(join(ROOT, "payload/source/codex_webui.c"))) {
    names.push("codex_webui.c");
  }
  const webuiDir = join(ROOT, "payload/source/webui");
  if (existsSync(webuiDir)) {
    for (const entry of readdirSync(webuiDir).sort()) {
      if (entry.endsWith(".c") || entry.endsWith(".h")) {
        names.push(`webui/${entry}`);
      }
    }
  }
  assert.ok(names.length > 0, "must scan at least one webui source file");
  return names;
}

describe("libc quirks on the hub", () => {
  it("never treats a successful pipe() as a failure", () => {
    const files = [
      ...webuiSources(),
      "codex_hal_ltcp.c",
      "codex_portal.c",
      "codex_dhcpd.c",
      "codex_bthid_keyboard.c",
      "codex_bt_pair_agent.c",
    ];
    for (const name of files) {
      const source = readFileSync(join(ROOT, "payload/source", name), "utf8");
      const zeroChecks = source.match(/\bpipe2?\s*\([^)]*\)\s*(?:!=|==)\s*0\b/g) ?? [];
      assert.deepEqual(zeroChecks, [], `${name}: check pipe() with < 0, not against 0`);
    }
  });
});
