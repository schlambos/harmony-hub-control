"use strict";

const crypto = require("node:crypto");

// Kept identical to Android's HubNames.kt. A test reads both files.
const HUB_ADJECTIVES = [
  "amber",
  "brave",
  "calm",
  "clever",
  "cozy",
  "crisp",
  "dancing",
  "eager",
  "fancy",
  "gentle",
  "glad",
  "happy",
  "jolly",
  "kind",
  "lively",
  "lucky",
  "mellow",
  "merry",
  "nimble",
  "noble",
  "peppy",
  "proud",
  "quiet",
  "sunny",
  "swift",
];

const HUB_NOUNS = [
  "acorn",
  "apple",
  "badger",
  "bear",
  "beaver",
  "berry",
  "bison",
  "bunny",
  "cedar",
  "cloud",
  "clover",
  "comet",
  "coral",
  "coyote",
  "cricket",
  "daisy",
  "dolphin",
  "eagle",
  "ember",
  "falcon",
  "fern",
  "finch",
  "forest",
  "fox",
  "gorilla",
];

const HUB_NAME_PATTERN = /^[a-z]+_[a-z]+$/;

function randomIndex(length, randomInt = crypto.randomInt) {
  return randomInt(length);
}

function randomHubName(randomInt = crypto.randomInt) {
  const adjective = HUB_ADJECTIVES[randomIndex(HUB_ADJECTIVES.length, randomInt)];
  const noun = HUB_NOUNS[randomIndex(HUB_NOUNS.length, randomInt)];
  return `${adjective}_${noun}`;
}

function normalizeHubName(value) {
  const name = String(value ?? "").trim();
  if (!name) return "";
  if (name.length > 40 || /[\u0000-\u001f\u007f]/.test(name)) {
    throw new Error("Hub name must be 1 to 40 printable characters");
  }
  return name;
}

function namesEqual(a, b) {
  return String(a ?? "").trim().toLowerCase() === String(b ?? "").trim().toLowerCase();
}

function isNameTaken(name, existingNames = [], exceptName = "") {
  return existingNames.some(
    (existing) => !namesEqual(existing, exceptName) && namesEqual(existing, name)
  );
}

/**
 * A random friendly name that is not in `existingNames`. With 625 combinations
 * this terminates quickly; the deterministic fallback keeps uniqueness even
 * if every combination is taken.
 */
function generateUniqueHubName(existingNames = [], randomInt = crypto.randomInt) {
  for (let attempt = 0; attempt < 1250; attempt += 1) {
    const candidate = randomHubName(randomInt);
    if (!isNameTaken(candidate, existingNames)) return candidate;
  }
  for (const adjective of HUB_ADJECTIVES) {
    for (const noun of HUB_NOUNS) {
      const candidate = `${adjective}_${noun}`;
      if (!isNameTaken(candidate, existingNames)) return candidate;
    }
  }
  let suffix = 2;
  const base = "hub";
  while (isNameTaken(`${base}_${suffix}`, existingNames)) suffix += 1;
  return `${base}_${suffix}`;
}

module.exports = {
  HUB_ADJECTIVES,
  HUB_NOUNS,
  HUB_NAME_PATTERN,
  randomHubName,
  normalizeHubName,
  namesEqual,
  isNameTaken,
  generateUniqueHubName,
};