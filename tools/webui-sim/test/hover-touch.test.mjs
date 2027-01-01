// A touch screen has no pointer to leave a control: iOS keeps :hover on the
// last control tapped until the next tap or scroll, so a key looked held down.
// Hover styles belong in @media (hover: hover).
import { it } from "node:test";
import assert from "node:assert/strict";
import { readdirSync, readFileSync } from "node:fs";

const CSS = new URL("../public/css/", import.meta.url);

/* Every selector with :hover, and whether a (hover: hover) query holds it. */
function hoverRules(css) {
  const rules = [];
  const open = [];
  let prelude = "";
  for (const char of css.replace(/\/\*[\s\S]*?\*\//g, "")) {
    if (char === "{") {
      const head = prelude.trim();
      if (head.includes(":hover")) {
        rules.push({ head, guarded: open.some((h) => /^@media\b.*\(hover:\s*hover\)/.test(h)) });
      }
      open.push(head);
      prelude = "";
    } else if (char === "}") {
      open.pop();
      prelude = "";
    } else if (char === ";") {
      prelude = "";
    } else {
      prelude += char;
    }
  }
  return rules;
}

it("hover styles apply only where a pointer can hover", () => {
  const all = readdirSync(CSS).filter((name) => name.endsWith(".css"))
    .flatMap((name) => hoverRules(readFileSync(new URL(name, CSS), "utf8")).map((rule) => ({ name, ...rule })));
  assert.ok(all.some((rule) => rule.head.startsWith(".rk:hover")), "the remote's keys have a hover style");
  assert.deepEqual(all.filter((rule) => !rule.guarded).map((rule) => `${rule.name}: ${rule.head}`), []);
});
