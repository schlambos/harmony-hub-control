/* The icons a remote with a screen draws for an on-screen button (#310).

   The remote ignores ButtonImageKey, ButtonImagePath and ImageId-: the icon
   comes from ButtonAction.FunctionId- alone, and only for the ids below,
   which @HGBaum tested on a Harmony Elite (issue #310, 1 to 270). The
   pictures here are a preview only; the remote draws its own.

   The pictures and their descriptions are @HGBaum's redrawn set (CC0), kept
   as files in icons/screen/ and built into screen-icon-art.js by
   tools/screen_icons.mjs, because the hub serves one script and no folder of
   loose files. An id without a picture there shows a small text mark
   instead, so the list below can run ahead of the pictures. */

import { icon, openSheet } from "../ui/shell.js";
import { SCREEN_ICON_ART, SCREEN_ICON_ART_ATTRS } from "./screen-icon-art.js";

/** Where the pictures' source files live (tools/screen_icons.mjs reads them). */
export const SCREEN_ICON_DIR = "icons/screen";
export const SCREEN_ICON_MAX = 300;

/* id: the FunctionId-. name: what the Elite shows, used when the picture set
   has no description for it. mark: the text shown when there is no picture.
   tint: a colour the remote uses for the icon, for the mark. */
const OWN_ICONS = [
  { id: 32, name: "Letter A in a box", mark: "A" },
  { id: 33, name: "Plus sign", mark: "+" },
  { id: 36, name: "Aspect ratio", mark: "AR" },
  { id: 37, name: "Headphones", mark: "HP" },
  { id: 38, name: "Letter B in a box", mark: "B" },
  { id: 39, name: "Back", mark: "BACK" },
  { id: 40, name: "Blue key", mark: "KEY", tint: "blue" },
  { id: 41, name: "Open book", mark: "BOOK" },
  { id: 42, name: "Brighter", mark: "SUN" },
  { id: 43, name: "Dimmer", mark: "sun" },
  { id: 44, name: "Document with magnifier", mark: "DOC" },
  { id: 49, name: "Letter C in a box", mark: "C" },
  { id: 53, name: "Record ring", mark: "REC", tint: "red" },
  { id: 57, name: "Cancel", mark: "X", tint: "blue" },
  { id: 58, name: "Letter D in a box", mark: "D" },
  { id: 62, name: "Down", mark: "v" },
  { id: 63, name: "Left", mark: "<" },
  { id: 64, name: "Right", mark: ">" },
  { id: 65, name: "Up", mark: "^" },
  { id: 66, name: "Disc", mark: "DISC" },
  { id: 67, name: "Disc 1", mark: "D1" },
  { id: 68, name: "Disc 2", mark: "D2" },
  { id: 69, name: "Disc 3", mark: "D3" },
  { id: 70, name: "Disc 4", mark: "D4" },
  { id: 71, name: "Disc 5", mark: "D5" },
  { id: 72, name: "Disc 6", mark: "D6" },
  { id: 74, name: "Eject", mark: "EJECT" },
  { id: 75, name: "Exit", mark: "EXIT" },
  { id: 76, name: "Fast forward", mark: ">>" },
  { id: 77, name: "Star", mark: "*" },
  { id: 80, name: "Frame step", mark: ">|" },
  { id: 83, name: "Green key", mark: "KEY", tint: "green" },
  { id: 85, name: "Info", mark: "i" },
  { id: 88, name: "TV", mark: "TV" },
  { id: 89, name: "Media Center", mark: "MC" },
  { id: 90, name: "Menu", mark: "MENU" },
  { id: 91, name: "Mute", mark: "MUTE" },
  { id: 92, name: "Music note", mark: "NOTE" },
  { id: 93, name: "Pictures", mark: "PICS" },
  { id: 94, name: "Radio", mark: "RADIO" },
  { id: 96, name: "Film strip", mark: "FILM" },
  { id: 101, name: "Play in a circle", mark: ">" },
  { id: 104, name: "Down (second style)", mark: "v" },
  { id: 105, name: "Up (second style)", mark: "^" },
  { id: 106, name: "Pause", mark: "||" },
  { id: 112, name: "Picture in picture", mark: "PIP" },
  { id: 113, name: "Play", mark: ">" },
  { id: 114, name: "Power off", mark: "PWR", tint: "red" },
  { id: 115, name: "Power on", mark: "PWR", tint: "green" },
  { id: 116, name: "Power", mark: "PWR" },
  { id: 125, name: "Record", mark: "REC", tint: "red" },
  { id: 127, name: "Red key", mark: "KEY", tint: "red" },
  { id: 128, name: "Repeat", mark: "RPT" },
  { id: 130, name: "Return", mark: "BACK" },
  { id: 131, name: "Rewind", mark: "<<" },
  { id: 135, name: "Search", mark: "FIND" },
  { id: 141, name: "Shuffle", mark: "SHUF" },
  { id: 142, name: "Full screen", mark: "FULL" },
  { id: 143, name: "Skip back", mark: "|<<" },
  { id: 144, name: "Skip forward", mark: ">>|" },
  { id: 145, name: "Sleep", mark: "MOON" },
  { id: 147, name: "Game square", mark: "SQ", tint: "purple" },
  { id: 149, name: "Subtitle", mark: "SUB" },
  { id: 150, name: "Teletext", mark: "TXT" },
  { id: 158, name: "Thumbs down", mark: "TD" },
  { id: 159, name: "Thumbs up", mark: "TU" },
  { id: 160, name: "Stopwatch", mark: "TIME" },
  { id: 161, name: "TV with antennas", mark: "TV" },
  { id: 162, name: "Download", mark: "DL" },
  { id: 163, name: "Game triangle", mark: "TRI", tint: "teal" },
  { id: 166, name: "Volume down", mark: "V-" },
  { id: 171, name: "Volume up", mark: "V+" },
  { id: 172, name: "Yellow key", mark: "KEY", tint: "yellow" },
  { id: 173, name: "Magnifier", mark: "FIND" },
  { id: 193, name: "3D", mark: "3D" },
  { id: 195, name: "Home", mark: "HOME" },
  { id: 196, name: "Closed captions", mark: "CC" },
  { id: 197, name: "Playlist", mark: "LIST" },
  { id: 200, name: "Calendar with clock", mark: "CAL" },
  { id: 201, name: "Wrench", mark: "TOOL" },
  { id: 203, name: "Xbox", mark: "XB" },
  { id: 204, name: "PlayStation", mark: "PS" },
  { id: 207, name: "Globe", mark: "WEB" },
  { id: 209, name: "Settings", mark: "SET" },
  { id: 212, name: "Clapperboard", mark: "CLIP" },
  { id: 215, name: "Music with rays", mark: "NOTE" },
  { id: 223, name: "Answer", mark: "CALL", tint: "green" },
  { id: 225, name: "Hang up", mark: "END", tint: "red" },
  { id: 226, name: "Zoom in", mark: "Z+" },
  { id: 227, name: "Zoom out", mark: "Z-" },
  { id: 259, name: "Number 1 in a circle", mark: "1" },
  { id: 260, name: "Number 2 in a circle", mark: "2" },
  { id: 261, name: "Plus in a circle", mark: "+" },
  { id: 262, name: "Minus in a circle", mark: "-" },
  { id: 267, name: "Game X", mark: "X" },
  { id: 268, name: "Game Y", mark: "Y" },
  { id: 269, name: "Game A", mark: "A" },
  { id: 270, name: "Game B", mark: "B" },
];

/* Every icon the picker offers: `name` is the picture set's description when
   it has one, `art` its picture's markup (null without one), `command` the
   command that carries this id on a hub, when the set names one. */
export const SCREEN_ICONS = OWN_ICONS.map((own) => {
  const drawn = SCREEN_ICON_ART[own.id];
  return {
    ...own,
    name: drawn?.name || own.name,
    art: drawn?.art ?? null,
    command: drawn?.command ?? "",
    placeholder: Boolean(drawn?.placeholder),
  };
});

const BY_ID = new Map(SCREEN_ICONS.map((icon) => [icon.id, icon]));

/** The icon the remote draws for a FunctionId, or null when it has none. */
export function screenIcon(id) {
  return BY_ID.get(Number(id)) ?? null;
}

/** A FunctionId the picker offers: an integer from 0 to SCREEN_ICON_MAX. */
export function cleanFunctionId(value) {
  const id = Math.floor(Number(value));
  if (!Number.isFinite(id) || id < 0) return 0;
  return Math.min(SCREEN_ICON_MAX, id);
}

function escapeText(value) {
  return String(value ?? "").replace(/[&<>"']/g, (c) => (
    { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]
  ));
}

/** One icon as markup: its picture when the set has one, its text mark
    otherwise. `art` overrides the set (tests pass null to see the mark). */
export function screenIconTile(id, { size = 24, art } = {}) {
  const icon = screenIcon(id);
  const drawn = art === undefined ? icon?.art : art;
  const name = icon ? `${icon.name} (${icon.id})` : `No icon (${cleanFunctionId(id)})`;
  if (icon && drawn) {
    return `<span class="screen-icon has-art" title="${escapeText(name)}">` +
      `<svg class="screen-icon-art" ${SCREEN_ICON_ART_ATTRS} ` +
      `width="${size}" height="${size}" aria-hidden="true" focusable="false">${drawn}</svg></span>`;
  }
  const mark = icon?.mark ?? "–";
  const tint = icon?.tint ? ` data-tint="${escapeText(icon.tint)}"` : "";
  return `<span class="screen-icon"${tint} title="${escapeText(name)}">` +
    `<span class="screen-icon-mark" aria-hidden="true">${escapeText(mark)}</span></span>`;
}

/** The icons whose id, description or command name matches a search. */
export function searchScreenIcons(query) {
  const q = String(query ?? "").trim().toLowerCase();
  if (!q) return SCREEN_ICONS;
  return SCREEN_ICONS.filter((icon) => String(icon.id).includes(q)
    || icon.name.toLowerCase().includes(q)
    || icon.command.toLowerCase().includes(q));
}

/** A picker's markup: every icon as a button, the current one pressed. */
export function screenIconGridMarkup({ current = 0, query = "" } = {}) {
  const chosen = cleanFunctionId(current);
  const rows = searchScreenIcons(query);
  const none = `<button type="button" class="screen-icon-choice" data-icon-pick="0" aria-pressed="${chosen === 0}">
      ${screenIconTile(0)}<span class="screen-icon-name">No icon</span></button>`;
  const icons = rows.map((icon) => `<button type="button" class="screen-icon-choice" data-icon-pick="${icon.id}" aria-pressed="${chosen === icon.id}">
      ${screenIconTile(icon.id)}<span class="screen-icon-name">${escapeText(icon.name)}</span></button>`).join("");
  return `<div class="screen-icon-grid" role="group" aria-label="Icon">${none}${icons}</div>`;
}

/** The picker as a sheet of its own: search, then the icons. Calls onPick
    with the chosen FunctionId (0 for no icon) and closes. */
export function openScreenIconPicker({ current = 0, onPick }) {
  let chosen = cleanFunctionId(current);
  let query = "";
  return openSheet({
    label: "Icon",
    className: "pick-sheet",
    render(content, close) {
      content.innerHTML = `<div class="pick-head">
          <h2 class="sheet-title" tabindex="-1" autofocus>Icon</h2>
          <button type="button" class="btn btn-filled btn-sm" data-icon-done>Done</button>
        </div>
        <div class="pick-scroll">
          <p class="pick-now">The remote draws its own picture for the icon you pick. These are a preview.</p>
          <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-icon-search placeholder="Search icons" aria-label="Search icons" autocomplete="off"></label>
          <div data-icon-grid></div>
        </div>`;
      const grid = content.querySelector("[data-icon-grid]");
      const draw = () => {
        grid.innerHTML = screenIconGridMarkup({ current: chosen, query });
      };
      content.addEventListener("click", (event) => {
        const choice = event.target.closest("[data-icon-pick]");
        if (choice) {
          chosen = cleanFunctionId(choice.dataset.iconPick);
          draw();
          return;
        }
        if (event.target.closest("[data-icon-done]")) {
          onPick?.(chosen);
          close();
        }
      });
      content.addEventListener("input", (event) => {
        if (event.target.matches("[data-icon-search]")) {
          query = event.target.value;
          draw();
        }
      });
      draw();
    },
  });
}
