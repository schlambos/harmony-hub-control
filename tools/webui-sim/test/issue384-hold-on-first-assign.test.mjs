/*
 * #384: in the activity wizard's Buttons step, assigning a command to a key
 * used to save it as a press and close the editor, so Hold could not be
 * chosen on the first try. The Hold tab and the press-type chips only exist
 * once the key has a press, and only when the editor stays open.
 *
 * The wizard sheet has no DOM harness in this suite, so these pin the source
 * paths that made the first assignment a dead end.
 */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

const read = (name) => readFileSync(new URL(`../public/js/views/${name}`, import.meta.url), "utf8");
const wizard = read("wizard.js");

describe("activity wizard key editor: press type on the first assignment (#384)", () => {
  it("keeps the editor open when a key gets its first press", () => {
    // The first press must not go through finish(), which closes the sheet.
    const pick = wizard.slice(wizard.indexOf('const row = event.target.closest("[data-pick-command]");'));
    assert.match(pick, /if \(!mapping\(\) && tab === "press"\)/);
    assert.match(pick, /setPress\(key, device, command\);\s*\n\s*changed\(\);\s*\n\s*drawTop\(\);\s*\n\s*drawList\(\);\s*\n\s*showCurrent\(\);/);
    // The old behaviour: every pick finished and closed.
    assert.doesNotMatch(
      pick.slice(0, pick.indexOf('const act = event.target.closest("[data-pick]")')),
      /if \(command\) finish\(/,
    );
  });

  it("keeps the editor open when a key gets its first press sequence", () => {
    const seq = wizard.slice(wizard.indexOf('const seqRow = event.target.closest("[data-pick-sequence]");'));
    assert.match(seq, /if \(!mapping\(\) && tab === "press"\)/);
    assert.match(seq, /setPressSequence\(key, seq\);/);
  });

  it("stays open on the Hold tab when Hold is different is chosen", () => {
    const mode = wizard.slice(wizard.indexOf('const modeBtn = event.target.closest("[data-pick-modebtn]");'));
    assert.match(mode, /if \(mode === "custom"\)/);
    assert.match(mode, /setPressMode\(key, mode\);\s*\n\s*changed\(\);\s*\n\s*tab = "hold";/);
  });

  it("still closes on a later pick, and offers a Done button", () => {
    assert.match(wizard, /data-pick="done">Done</);
    assert.match(wizard, /if \(act === "done"\) \{\s*\n\s*close\(\);/);
    assert.match(wizard, /finish\(\(\) => \(tab === "hold" \? setHold\(key, device, command\) : setPress\(key, device, command\)\)\);/);
  });

  it("enables the Hold tab as soon as the key has a press", () => {
    assert.match(wizard, /if \(b\.dataset\.pickTab === "hold"\) b\.disabled = !m;/);
  });
});
