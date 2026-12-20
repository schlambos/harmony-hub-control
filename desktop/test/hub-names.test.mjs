import assert from "node:assert/strict";
import fs from "node:fs";
import test from "node:test";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const {
  HUB_ADJECTIVES,
  HUB_NOUNS,
  HUB_NAME_PATTERN,
  randomHubName,
  normalizeHubName,
  isNameTaken,
  generateUniqueHubName,
} = require("../src/hub-names.js");

test("hub names are adjective_noun from 25 friendly adjectives and 25 friendly nouns", () => {
  assert.equal(HUB_ADJECTIVES.length, 25);
  assert.equal(HUB_NOUNS.length, 25);
  assert.equal(new Set(HUB_ADJECTIVES).size, 25);
  assert.equal(new Set(HUB_NOUNS).size, 25);
  for (const word of [...HUB_ADJECTIVES, ...HUB_NOUNS]) {
    assert.match(word, /^[a-z]+$/);
  }
  for (let i = 0; i < 50; i += 1) {
    assert.match(randomHubName(), HUB_NAME_PATTERN);
  }
});

test("generated names never repeat one that is in use", () => {
  const existing = ["fancy_gorilla", "Dancing_Apple"];
  for (let i = 0; i < 200; i += 1) {
    assert.equal(isNameTaken(generateUniqueHubName(existing), existing), false);
  }
  const all = [];
  for (const adjective of HUB_ADJECTIVES) {
    for (const noun of HUB_NOUNS) {
      all.push(`${adjective}_${noun}`);
    }
  }
  assert.equal(all.length, 625);
  assert.equal(generateUniqueHubName(all), "hub_2");
  assert.equal(generateUniqueHubName([...all, "hub_2"]), "hub_3");
});

test("hub names are trimmed, bounded, and printable", () => {
  assert.equal(normalizeHubName("  Living Room  "), "Living Room");
  assert.equal(normalizeHubName(""), "");
  assert.equal(normalizeHubName(null), "");
  assert.throws(() => normalizeHubName("x".repeat(41)), /1 to 40/);
  assert.throws(() => normalizeHubName("bad\nname"), /printable/);
});

test("desktop and Android share the same word list", () => {
  const kt = fs.readFileSync(
    new URL("../../Android/core-protocol/src/main/kotlin/app/melodious/protocol/model/HubNames.kt", import.meta.url),
    "utf8"
  );
  const section = (name) => {
    const match = kt.match(new RegExp(`${name} = listOf\\(([\\s\\S]*?)\\)`));
    assert.ok(match, `${name} list found in HubNames.kt`);
    return [...match[1].matchAll(/"([a-z]+)"/g)].map((m) => m[1]);
  };
  assert.deepEqual(section("ADJECTIVES"), HUB_ADJECTIVES);
  assert.deepEqual(section("NOUNS"), HUB_NOUNS);
});
