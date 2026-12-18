// Activity image tiles (ui/shell.js imageTile) and the advanced editor's icon
// picker glyphs (views/advanced-editor.js), which must stay the shell's own icons.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

describe("image tiles", () => {
  it("stop asking for an image the hub didn't have, until images change", async () => {
    const handlers = {};
    const previous = globalThis.document;
    globalThis.document = { addEventListener: (type, fn) => { handlers[type] = fn; } };
    let shell;
    try {
      shell = await import(`../public/js/ui/shell.js?image-tile=${Date.now()}`);
    } finally {
      globalThis.document = previous;
    }
    const url = "/api/remote-images/image?name=1_ab";
    const withImage = shell.imageTile(url, "tv", { size: 48 });
    assert.match(withImage, /<img class="m-tile-img" src="\/api\/remote-images\/image\?name=1_ab"/);
    assert.match(withImage, /<svg/);
    assert.equal(shell.imageTile("", "tv", { size: 48 }), shell.iconTile("tv", { size: 48 }));

    let removed = false;
    handlers.error({ target: { tagName: "IMG", classList: { contains: (c) => c === "m-tile-img" },
      getAttribute: () => url, remove: () => { removed = true; } } });
    assert.equal(removed, true);
    assert.equal(shell.imageTile(url, "tv", { size: 48 }), shell.iconTile("tv", { size: 48 }));
    assert.match(shell.imageTile("/api/remote-images/image?name=2_cd", "tv"), /<img/);

    handlers.error({ target: { tagName: "IMG", classList: { contains: () => false }, getAttribute: () => "/other.png", remove() {} } });
    handlers["melodious:images-changed"]();
    assert.match(shell.imageTile(url, "tv", { size: 48 }), /<img/);
  });

  it("hide their icon while the image is in the tile, so a transparent image doesn't show it", () => {
    const css = readFileSync(new URL("../public/css/app.css", import.meta.url), "utf8");
    assert.match(css, /\n\.m-tile--image:has\(\.m-tile-img\) > \.ic \{\s*visibility: hidden;\s*\}/);
  });
});

describe("icon picker glyphs", () => {
  it("are the shell's own icons", () => {
    const view = readFileSync(new URL("../public/js/views/advanced-editor.js", import.meta.url), "utf8");
    const glyphs = JSON.parse(view.match(/const ICON_GLYPHS = (\[[^\]]*\]);/)[1]);
    const icons = readFileSync(new URL("../public/js/ui/icons.js", import.meta.url), "utf8");
    assert.ok(glyphs.length >= 10);
    for (const glyph of glyphs) assert.match(icons, new RegExp(`\\n  ${glyph}: '`), `${glyph} is in icons.js`);
    // The tile is drawn from the icon's own path data, not a copy of it.
    assert.match(view, /icon\(icon\$\.glyph\)\.matchAll/);
  });
});

describe("icon picker backgrounds", () => {
  const view = readFileSync(new URL("../public/js/views/advanced-editor.js", import.meta.url), "utf8");
  const sourceFunction = (pattern) => {
    const source = view.match(pattern)?.[0];
    assert.ok(source, "function is present");
    return source;
  };

  it("keeps the existing colours and adds black and transparent", () => {
    const colors = JSON.parse(view.match(/const ICON_COLORS = (\[[^\]]*\]);/)[1]);
    assert.deepEqual(colors, ["#f26e21", "#1e88e5", "#43a047", "#8e24aa", "#e53935", "#455a64", "#000000", "none"]);
  });

  it("renders black and a labelled, visible transparent choice", () => {
    const source = sourceFunction(/function iconColorHtml\([^)]*\) \{[\s\S]*?\n\}/);
    const render = new Function(`${source}; return iconColorHtml;`)();
    const black = render("#000000", false);
    const none = render("none", true);
    assert.match(black, /data-color="#000000"/);
    assert.match(black, /aria-pressed="false"/);
    assert.match(black, /aria-label="Colour #000000"/);
    assert.match(none, /data-color="none"/);
    assert.match(none, /aria-pressed="true"/);
    assert.match(none, /aria-label="No background \(transparent\)"/);
    assert.match(none, />None<\/button>/);
    assert.match(none, /--swatch:transparent/);
    assert.doesNotMatch(none, /--swatch:#000000/);
  });

  it("draws existing colours and black alike, but no background fill for transparent", () => {
    const source = sourceFunction(/  function tile\(size, draw\) \{[\s\S]*?\n  \}/);
    const render = (color) => {
      const calls = [];
      const g = {
        fillStyle: "",
        beginPath() { calls.push(["beginPath"]); },
        roundRect(...args) { calls.push(["roundRect", ...args]); },
        fill() { calls.push(["fill", this.fillStyle]); },
      };
      const canvas = {
        getContext: () => g,
        toDataURL: (type) => { calls.push(["png", type]); return "data:image/png;base64,"; },
      };
      const document = { createElement: (tag) => { assert.equal(tag, "canvas"); return canvas; } };
      const tile = new Function("document", "icon$", `${source}; return tile;`)(document, { color });
      tile(70, () => calls.push(["glyph"]));
      return calls;
    };
    for (const color of ["#f26e21", "#1e88e5", "#43a047", "#8e24aa", "#e53935", "#455a64", "#000000"]) {
      assert.deepEqual(render(color), [
        ["beginPath"], ["roundRect", 0, 0, 70, 70, 70 * 0.22], ["fill", color], ["glyph"], ["png", "image/png"],
      ]);
    }
    assert.deepEqual(render("none"), [["glyph"], ["png", "image/png"]]);
  });
});
