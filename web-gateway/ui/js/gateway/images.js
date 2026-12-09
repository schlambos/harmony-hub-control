/* Activity icons in the web app's own tiles.

   An activity with its own icon on the hub (ImageKey "Activity/<name>.png",
   the remote-images feature of upstream PR #237) shows that image over its
   tile wherever the supported views show the activity: the Remote tab's
   cards when everything is off, the activity switcher, and the Activities
   list and running card. The tile, its size, rounding and symbol are the
   web app's own (ui/shell.js iconTile); the image is laid over it
   (css/gateway.css), so the symbol shows while the image loads and stays
   when it can't. Nothing moves when the image arrives, and drawing a view
   never waits for one.

   The views draw their markup as before; this module adds the image to
   the tiles they drew, in the same task (a MutationObserver runs before the
   browser paints), and changes only the image when the icons change. A
   mutation is handled where it happened: only the tiles in what was added
   (or the activity the added part belongs to), not every tile of every
   view, so the work per view change follows what that view drew. A change
   of the icons themselves (state) still goes over every tile.

   Images come from the gateway, never from the hub:
   /activity-images/<version>/<name>.png, for names in the catalog. The
   version is the gateway's image generation (state.images.version): it
   moves when the hub's icons may have changed, so a new image always has a
   new URL and an answer for an old URL can't replace a newer image. An
   image that fails isn't asked for again until the version or the
   gateway's image status changes. */

import { activityImageName, gatewayInfo, state as hub, subscribe } from "../state.js";

const failed = new Set(); // URLs that failed in this generation
let seen = ""; // version + status the failures belong to

/* Where an activity's tile is, and which activity it is. */
const PLACES = [
  [".off-card[data-start]", (el) => el.dataset.start], // Remote, everything off
  [".sheet-row[data-switch]", (el) => el.dataset.switch], // Remote, the activity switcher
  [".act-row", (el) => el.querySelector("[data-menu-for]")?.dataset.menuFor], // Activities list
  [".run-card", () => hub.currentId], // Activities, running now
];

/** The gateway URL of an activity's own icon, or "" to keep its symbol. */
export function activityImageUrl(id) {
  const images = gatewayInfo.images;
  const name = id && id !== "-1" ? activityImageName(id) : "";
  if (!name || !images?.version) return "";
  // A hub without the image API, or one the gateway can't reach or sign in to: the symbol.
  if (images.status !== "supported" && images.status !== "unknown") return "";
  const url = `/activity-images/${encodeURIComponent(images.version)}/${encodeURIComponent(name)}.png`;
  return failed.has(url) ? "" : url;
}

function setImage(tile, url) {
  let img = tile.querySelector(":scope > img.m-tile-img");
  if (!url) {
    if (img) img.remove();
    tile.classList.remove("m-tile--image");
    return;
  }
  if (img?.getAttribute("src") === url) return;
  if (!img) {
    img = document.createElement("img");
    img.className = "m-tile-img";
    img.alt = "";
    img.decoding = "async";
    img.draggable = false;
    tile.append(img);
  }
  tile.classList.add("m-tile--image");
  img.setAttribute("src", url);
}

const ANY_PLACE = PLACES.map(([selector]) => selector).join(", ");

function decoratePlace(place, idOf) {
  const tile = place.querySelector(".m-tile");
  if (tile) setImage(tile, activityImageUrl(String(idOf(place) ?? "")));
}

/** Every tile in root (a state change: the icons' URLs may have moved). */
export function decorate(root = document) {
  for (const [selector, idOf] of PLACES) {
    for (const place of root.querySelectorAll(selector)) decoratePlace(place, idOf);
  }
}

/** The tiles a mutation added: places inside the added nodes, or around them. */
function decorateAdded(nodes) {
  const places = new Set();
  for (const node of nodes) {
    if (node.nodeType !== Node.ELEMENT_NODE || !node.isConnected) continue;
    const around = node.closest(ANY_PLACE);
    if (around) places.add(around);
    for (const place of node.querySelectorAll(ANY_PLACE)) places.add(place);
  }
  for (const place of places) {
    const entry = PLACES.find(([selector]) => place.matches(selector));
    if (entry) decoratePlace(place, entry[1]);
  }
}

export function installActivityImages() {
  // A tile image that can't load leaves its symbol. Load errors don't bubble.
  document.addEventListener("error", (event) => {
    const img = event.target;
    if (!(img instanceof HTMLImageElement) || !img.classList.contains("m-tile-img")) return;
    failed.add(img.getAttribute("src"));
    const tile = img.parentElement;
    img.remove();
    tile?.classList.remove("m-tile--image");
  }, true);

  const added = new Set();
  new MutationObserver((records) => {
    const first = added.size === 0;
    for (const record of records) for (const node of record.addedNodes) added.add(node);
    if (!first || added.size === 0) return;
    queueMicrotask(() => {
      const nodes = [...added];
      added.clear();
      decorateAdded(nodes);
    });
  }).observe(document.body, { childList: true, subtree: true });

  subscribe(() => {
    const images = gatewayInfo.images;
    const now = images ? `${images.version} ${images.status}` : "";
    if (now !== seen) {
      seen = now;
      failed.clear();
    }
    decorate();
  });
  decorate();
}
