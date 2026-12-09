/* The web gateway's shell, served at js/app.js in place of the hub shell
   (tools/webui-sim/public/js/app.js). Adapted from that file (Copyright (c)
   2026 Matthew Gibbons, MIT License; licenses/melodious-license.txt): the
   same tabs, navigation bar markup, history handling and routing, with
   only the views the gateway supports.

   - Remote, Activities and Devices are the web app's own views, unchanged;
     Settings is the gateway's page (gateway/pages.js). The setup pages
     (wizard, editor, on-screen buttons, favorite channels, remotes,
     Bluetooth, MQTT, Wi-Fi, Ethernet, Backup, System, a device's settings,
     Send all, the IR lab) keep their addresses and open a "Not available
     through the web gateway" page instead.
   - One document, one gateway socket: a view change only shows another
     section, rendered from the shared state (js/state.js); it fetches
     nothing and doesn't reconnect.
   - Leaving a view, hiding or closing the page, or a new catalog lets go
     of any held key at once (the release goes out; nothing waits for its
     answer).
   - The connection banner uses the web app's banner, with the gateway's
     own wording when the gateway itself can't be reached, and says so
     while the hub is connected but hasn't reported its current state on
     that connection yet (what's shown is the last known state). */

import * as hub from "./state.js";
import { icon } from "./ui/icons.js";
import { setAppBar } from "./ui/shell.js";
import { createRemoteView } from "./views/remote.js";
import { createActivitiesHomeView } from "./views/activities-home.js";
import { createDevicesView } from "./views/devices.js";
import { releaseAllHolds } from "./views/key-repeat.js";
import { gateway } from "./gateway/runtime.js";
import { installGuard } from "./gateway/guard.js";
import { installActivityImages } from "./gateway/images.js";
import { installNetworkBadges } from "./gateway/badges.js";
import { createGatewaySettingsView, createUnavailableView } from "./gateway/pages.js";

/* The app's four tabs. Sub-pages name their parent tab: they get the back
   arrow bar and keep that tab highlighted. */
const TABS = [
  { route: "remote", label: "Remote", icon: "settings_remote" },
  { route: "activities", label: "Activities", icon: "play_arrow" },
  { route: "devices", label: "Devices", icon: "tv" },
  { route: "settings", label: "Settings", icon: "settings" },
];

const ROUTES = {
  remote: { section: "view-remote", factory: createRemoteView, title: "Remote" },
  activities: { section: "view-activities-home", factory: createActivitiesHomeView, title: "Activities" },
  devices: { section: "view-devices", factory: createDevicesView, title: "Devices" },
  settings: { section: "view-settings", factory: createGatewaySettingsView, title: "Settings" },
};

/* The hub shell's setup pages: same addresses, parents and titles. */
const UNAVAILABLE_ROUTES = {
  wizard: { parent: "activities", title: "Activity setup" },
  editor: { parent: "activities", title: "Advanced editor" },
  touch: { parent: "activities", title: "On-screen buttons" },
  favorites: { parent: "activities", title: "Favorite channels" },
  remotes: { parent: "settings", title: "Remotes" },
  activitybuttons: { parent: "settings", title: "Activity buttons" },
  homebuttons: { parent: "settings", title: "Home control buttons" },
  bluetooth: { parent: "settings", title: "Bluetooth" },
  mqtt: { parent: "settings", title: "MQTT" },
  wifi: { parent: "settings", title: "Wi-Fi" },
  ethernet: { parent: "settings", title: "Wired Ethernet" },
  backup: { parent: "settings", title: "Backup" },
  system: { parent: "settings", title: "System" },
};

/* A device's setup pages, which the Devices view would draw itself. */
const DEVICE_SUBPAGES = { settings: "Device settings", sweep: "Send all commands" };

/* Older hashes keep working: Home and Control became the Remote tab, and IR
   setup moved into the Devices tab. */
const ALIASES = { control: "remote", home: "remote", ir: "devices" };

const UNAVAILABLE_SECTION = "view-gateway-unavailable";

const views = new Map();
let current = null;
let currentHash = "";

/* Each history entry the app shows carries its position, so a move can be
   taken back exactly when a view asks to stay (forward after Back, back
   after a link or a typed address). Rewriting an address keeps the entry's
   stamp. */
let position = 0;
let restoring = false;

function stampEntry() {
  const stamp = history.state?.melodiousPos;
  if (typeof stamp === "number") position = stamp;
  else {
    position += 1;
    history.replaceState({ ...(history.state ?? {}), melodiousPos: position }, "");
  }
}

function rewriteHash(hash) {
  history.replaceState(history.state, "", hash);
}

function unavailableSection() {
  let section = document.getElementById(UNAVAILABLE_SECTION);
  if (!section) {
    // One more view section, like the page's own: the main area, hidden until used.
    section = document.createElement("section");
    section.className = "view";
    section.id = UNAVAILABLE_SECTION;
    section.dataset.view = "unavailable";
    section.setAttribute("aria-label", "Not available");
    section.hidden = true;
    document.getElementById("main").appendChild(section);
  }
  return section;
}

function viewFor(name) {
  if (!views.has(name)) {
    if (name === "unavailable") {
      const section = unavailableSection();
      views.set(name, { section, view: createUnavailableView(section) });
    } else {
      const route = ROUTES[name];
      const section = document.getElementById(route.section);
      views.set(name, { section, view: route.factory(section) });
    }
  }
  return views.get(name);
}

/** "#devices/123" -> { name: "devices", args: ["123"] }; a setup page -> "unavailable"; unknown -> null. */
function parseHash() {
  const [head, ...rest] = location.hash.replace(/^#/, "").split("/");
  const name = ALIASES[head] ?? head;
  const args = rest.filter(Boolean);
  if (name === "devices" && (args[0] === "lab" || (args.length > 1 && DEVICE_SUBPAGES[args[1]]))) {
    const title = args[0] === "lab" ? "The IR lab" : DEVICE_SUBPAGES[args[1]];
    const back = args[0] === "lab" ? "#devices" : `#devices/${args[0]}`;
    return { name: "unavailable", args, page: { title, parent: "devices", back } };
  }
  if (ROUTES[name]) return { name, args };
  const setup = UNAVAILABLE_ROUTES[name];
  if (setup) return { name: "unavailable", args, page: { ...setup, back: `#${setup.parent}` } };
  return null;
}

/* -- Navigation bar / rail ------------------------------------------------- */

function renderNav() {
  const nav = document.getElementById("nav");
  const favicon = document.querySelector("link[rel~='icon']")?.getAttribute("href") ?? "";
  nav.innerHTML = `
    <a class="nav-brand" href="#remote" aria-label="Melodious">
      ${favicon ? `<img src="${favicon}" alt="" width="40" height="40">` : ""}
      <span>Melodious</span>
    </a>
    ${TABS.map((t) => `<a class="nav-item" href="#${t.route}" data-tab="${t.route}">
        <span class="nav-pill">${icon(`${t.icon}_outlined`, { cls: "nav-icon-off" })}${icon(t.icon, { cls: "nav-icon-on" })}</span>
        <span class="nav-label">${t.label}</span>
      </a>`).join("")}`;
}

function tabOf(name, page) {
  if (name === "unavailable") return page.parent === "remotes" ? "settings" : page.parent;
  return name;
}

function markTab(tab) {
  document.querySelectorAll(".nav-item").forEach((link) => {
    if (link.dataset.tab === tab) link.setAttribute("aria-current", "page");
    else link.removeAttribute("aria-current");
  });
}

/* -- Routing ---------------------------------------------------------------- */

let navSeq = 0;

/* Marks for measuring a view change: from the route to the frame after it
   was drawn (performance.measure "melodious:view"). Tests read them; the
   app doesn't depend on them. */
function measureView(name, start) {
  const seq = ++navSeq;
  requestAnimationFrame(() => {
    setTimeout(() => {
      try {
        performance.measure("melodious:view", { start, end: performance.now(), detail: { name, seq } });
      } catch (_) {}
    }, 0);
  });
}

function show({ name, args, page }) {
  const start = performance.now();
  const next = viewFor(name);
  if (current && current !== next) {
    // A held key must not outlive the view it was pressed on.
    releaseAllHolds();
  }
  if (current && current.section !== next.section) {
    current.section.hidden = true;
    current.section.classList.remove("active");
    current.view.onHide?.();
  }
  next.section.hidden = false;
  next.section.classList.add("active");
  // Every navigation starts at the top, also within one view (list → device).
  window.scrollTo(0, 0);
  if (name === "unavailable") {
    markTab(tabOf(name, page));
    setAppBar({ title: page.title, back: page.back.replace(/^#/, "") });
    document.body.dataset.route = name;
    next.view.onShow?.({ args, title: page.title, back: page.back, backLabel: "Go back" });
    document.title = `${page.title} · Melodious`;
  } else {
    const route = ROUTES[name];
    markTab(tabOf(name));
    setAppBar(null);
    document.body.dataset.route = name;
    next.view.onShow?.({ args });
    document.title = `${route.title} · Melodious`;
  }
  current = next;
  currentHash = location.hash;
  stampEntry();
  measureView(name, start);
}

let asking = false;

async function route() {
  if (restoring) {
    restoring = false;
    if (location.hash === currentHash) return;
  }
  if (asking) return;
  if (current?.view.confirmLeave && location.hash !== currentHash) {
    asking = true;
    const leave = await current.view.confirmLeave();
    asking = false;
    if (!leave) {
      const stamp = history.state?.melodiousPos;
      const delta = position - (typeof stamp === "number" ? stamp : position + 1);
      if (delta) {
        restoring = true;
        history.go(delta);
      } else {
        rewriteHash(currentHash);
      }
      return;
    }
  }
  const parsed = parseHash();
  if (!parsed) {
    rewriteHash("#remote");
    show({ name: "remote", args: [] });
    return;
  }
  const head = location.hash.replace(/^#/, "").split("/")[0];
  if (ALIASES[head]) rewriteHash(`#${[ALIASES[head], ...parsed.args].join("/")}`);
  show(parsed);
}

/* -- Connection banner (the app's ConnectionBanner) -------------------------- */

const banner = document.getElementById("connBanner");
const SYNC_GRACE_MS = 400; // a resume check or a digest that answers at once shouldn't flash the banner
const SYNCING_TEXT = "Waiting for your hub's current state…";
let bannerTimer = null;
let bannerText = "";

function bannerFor(s) {
  const g = hub.gatewayInfo;
  if (!g.live && (g.socket === "offline" || s.configLoaded)) {
    return g.socket === "offline"
      ? "Can't reach the web gateway · tap to retry"
      : "Reconnecting to the web gateway…";
  }
  if (s.configLoaded && !s.configError && !s.hubConnected) return "Can't reach your hub · tap to retry";
  // Connected, but what's shown is from before this hub connection.
  if (s.configLoaded && !s.configError && !s.stateFresh) return SYNCING_TEXT;
  return "";
}

function paintBanner(text) {
  if (!banner) return;
  bannerText = text;
  banner.hidden = !text;
  if (text) {
    const glyph = text === SYNCING_TEXT ? "schedule" : "wifi_off";
    banner.innerHTML = `<button type="button" class="banner-btn">${icon(glyph, { size: 18 })}<span>${text}</span></button>`;
  }
}

function renderBanner(s) {
  const text = bannerFor(s);
  clearTimeout(bannerTimer);
  if (text === bannerText) return;
  // Losing the socket shows at once; an unconfirmed resume or a hub state
  // that is on its way waits a moment.
  const settling = (hub.gatewayInfo.socket === "open" && !hub.gatewayInfo.live) || text === SYNCING_TEXT;
  if (text && !bannerText && settling) {
    bannerTimer = setTimeout(() => paintBanner(bannerFor(hub.state)), SYNC_GRACE_MS);
    return;
  }
  paintBanner(text);
}

banner?.addEventListener("click", () => {
  hub.pollStateDigest();
});

hub.subscribe(renderBanner);

/* -- Holds: let go whenever the page can't see the key ------------------------ */

let lastCatalog = null;
hub.subscribe((s) => {
  if (s.config !== lastCatalog) {
    if (lastCatalog) releaseAllHolds();
    // A retired catalog (a gateway that has none yet): a device page's bar
    // must not keep the old device's name and actions while it loads. The
    // Devices view's own neutral bar, as it shows for a device that is gone;
    // the view sets the device's bar again from the next catalog.
    if (lastCatalog && !s.config && document.body.dataset.route === "devices" && location.hash.split("/")[1]) {
      setAppBar({ title: "Device", back: "devices" });
    }
    lastCatalog = s.config;
  }
});
window.addEventListener("pagehide", releaseAllHolds);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) releaseAllHolds();
});
document.addEventListener("lostpointercapture", (event) => {
  if (event.target?.closest?.("[data-key]")) releaseAllHolds();
});

/* -- Boot ---------------------------------------------------------------------- */

// The Keyboard tab needs the hub's Bluetooth keyboard API, which the gateway
// doesn't offer: open the remote on its Buttons tab.
try {
  if (localStorage.getItem("melodious.remoteMode") === "keyboard") localStorage.setItem("melodious.remoteMode", "buttons");
} catch (_) {}

installGuard();
installActivityImages();
installNetworkBadges();
gateway.start();
renderNav();
window.addEventListener("hashchange", route);
route();
