/*
 * The pictures in the on-screen button icon picker (#310): @HGBaum's redrawn
 * set, one per FunctionId a Harmony Elite draws an icon for. They live as
 * files in public/icons/screen/ and are built into screen-icon-art.js,
 * because the hub serves one script and no folder of loose files. An icon
 * without a picture falls back to its text mark.
 */

import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync, readdirSync } from "node:fs";
import { ART_MODULE, ICON_DIR, SVG_OPEN, iconName, pictureBody, renderArtModule } from "../../screen_icons.mjs";
import { SCREEN_ICON_ART, SCREEN_ICON_ART_ATTRS } from "../public/js/views/screen-icon-art.js";
import {
  SCREEN_ICONS,
  screenIcon,
  screenIconGridMarkup,
  screenIconTile,
  searchScreenIcons,
} from "../public/js/views/screen-icons.js";

const listed = JSON.parse(readFileSync(new URL("../public/icons/screen/icons.json", import.meta.url), "utf8"));

describe("the icon set's files", () => {
  it("has one picture for each of the 98 ids, and nothing else", () => {
    assert.equal(listed.length, 98);
    const files = readdirSync(ICON_DIR).filter((name) => name.endsWith(".svg")).sort();
    assert.deepEqual(files, listed.map((entry) => `${entry.functionId}.svg`).sort());
    for (const entry of listed) assert.ok(entry.description, `${entry.functionId} has a description`);
  });

  it("names the same ids the picker offers", () => {
    assert.deepEqual(listed.map((e) => e.functionId).sort((a, b) => a - b), SCREEN_ICONS.map((icon) => icon.id));
  });

  it("keeps the four brand icons as neutral text placeholders", () => {
    const placeholders = listed.filter((entry) => entry.placeholder).map((entry) => entry.functionId);
    assert.deepEqual(placeholders, [89, 161, 203, 204]);
    for (const [id, label] of [[89, "MCE"], [161, "DVR"], [203, "XBOX"], [204, "PS"]]) {
      const svg = readFileSync(new URL(`../public/icons/screen/${id}.svg`, import.meta.url), "utf8");
      assert.match(svg, new RegExp(`<text[^>]*>${label}</text>`), `${id} is the text ${label}`);
      assert.doesNotMatch(svg, /<path/, `${id} draws no logo`);
      assert.equal(screenIcon(id).placeholder, true);
    }
  });

  it("is credited, with its licence", () => {
    const credit = readFileSync(new URL("../../../third_party/hgbaum-screen-icons/README.md", import.meta.url), "utf8");
    assert.match(credit, /@HGBaum/);
    assert.match(credit, /CC0 1\.0/);
    assert.match(readFileSync(new URL("../../../README.md", import.meta.url), "utf8"), /third_party\/hgbaum-screen-icons\//);
  });
});

describe("building the pictures into the bundle", () => {
  it("the committed module is what the tool writes from the files", () => {
    assert.ok(existsSync(ART_MODULE));
    assert.equal(readFileSync(ART_MODULE, "utf8"), renderArtModule(), "run `node tools/screen_icons.mjs`");
  });

  it("carries each picture's inner markup unchanged", () => {
    for (const entry of listed) {
      const svg = readFileSync(new URL(`../public/icons/screen/${entry.file}`, import.meta.url), "utf8").trim();
      assert.equal(`${SVG_OPEN}${SCREEN_ICON_ART[entry.functionId].art}</svg>`, svg, entry.file);
    }
    assert.match(SCREEN_ICON_ART_ATTRS, /viewBox="0 0 48 48"/);
    assert.match(SCREEN_ICON_ART_ATTRS, /stroke="#ffffff"/);
  });

  it("refuses a picture that is more than a drawing", () => {
    const wrap = (body) => `${SVG_OPEN}${body}</svg>`;
    assert.equal(pictureBody(wrap('<rect x="1" y="1" width="2" height="2"/><text x="1" y="1">A</text>')), '<rect x="1" y="1" width="2" height="2"/><text x="1" y="1">A</text>');
    assert.throws(() => pictureBody(wrap("<script>alert(1)</script>")), /not a drawing element/);
    assert.throws(() => pictureBody(wrap('<rect onload="x()"/>')), /not allowed/);
    assert.throws(() => pictureBody(wrap('<image href="http://example.com/x.png"/>')), /not a drawing element|not allowed/);
    assert.throws(() => pictureBody(wrap('<rect fill="url(#g)"/>')), /not plain/);
    assert.throws(() => pictureBody(wrap("<rect/><!-- note -->")), /does not draw/);
    assert.throws(() => pictureBody('<svg viewBox="0 0 10 10"><rect/></svg>'), /shared <svg> opening tag/);
  });

  it("shows a description as a name", () => {
    assert.equal(iconName("letter A in a box"), "Letter A in a box");
    assert.equal(iconName("i in a circle"), "i in a circle", "a letter's own name keeps its case");
    assert.equal(iconName("X in a blue circle (cancel)"), "X in a blue circle (cancel)");
    assert.equal(iconName("TV set labelled TV"), "TV set labelled TV");
  });
});

describe("the picker shows the pictures", () => {
  it("every icon it offers has its picture and its description from icons.json", () => {
    for (const entry of listed) {
      const icon = screenIcon(entry.functionId);
      assert.equal(icon.name, iconName(entry.description), `${entry.functionId}`);
      assert.ok(icon.art.length > 0, `${entry.functionId} has a picture`);
      assert.equal(icon.command, entry.commandName ?? "");
    }
    assert.equal(screenIcon(195).name, "House");
    assert.equal(screenIcon(36).name, "Crop frame (aspect ratio)");
  });

  it("draws a picture inline, with no request to the hub", () => {
    const tile = screenIconTile(195);
    assert.match(tile, /class="screen-icon has-art"/);
    assert.match(tile, /<svg class="screen-icon-art"[^>]*viewBox="0 0 48 48"[^>]*aria-hidden="true"/);
    assert.ok(tile.includes(SCREEN_ICON_ART[195].art));
    assert.match(tile, /title="House \(195\)"/);
    assert.doesNotMatch(tile, /<img|src=|screen-icon-mark/);
    const grid = screenIconGridMarkup({ current: 195 });
    assert.equal(grid.match(/<svg class="screen-icon-art"/g).length, 98, "all 98 pictures are in the grid");
    assert.match(grid, /data-icon-pick="195" aria-pressed="true"/);
    assert.match(grid, /<span class="screen-icon-name">House<\/span>/);
  });

  it("falls back to the text mark where a picture is missing", () => {
    const tile = screenIconTile(195, { art: null });
    assert.match(tile, /class="screen-icon"/);
    assert.match(tile, /<span class="screen-icon-mark" aria-hidden="true">HOME<\/span>/);
    assert.doesNotMatch(tile, /<svg/);
    // A coloured icon keeps its tint on the mark.
    assert.match(screenIconTile(114, { art: null }), /data-tint="red"/);
    // "No icon", and an id the remote draws nothing for, are a dash.
    assert.match(screenIconTile(0), />–</);
    assert.match(screenIconTile(238), />–</);
    assert.doesNotMatch(screenIconTile(238), /<svg/);
  });

  it("searches by id, by description and by the command that carries the id", () => {
    assert.deepEqual(searchScreenIcons("195").map((icon) => icon.id), [195]);
    assert.deepEqual(searchScreenIcons("house").map((icon) => icon.id), [195]);
    assert.ok(searchScreenIcons("PowerOff").some((icon) => icon.id === 114));
    assert.ok(searchScreenIcons("power").length >= 3);
    assert.equal(searchScreenIcons("").length, 98);
  });
});
