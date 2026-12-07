/* The two pages the gateway shell adds, built only from the web app's own
   pieces (ui/shell.js: screenTitle, sectionLabel, listRow, iconTile; the
   .m-list, .m-row, .m-empty and .btn styles):

   - Settings (#settings): the hub card, as the hub version shows it, plus
     the gateway's connection; the hub's setup pages are listed in the
     disabled row style, because they are not available through the
     gateway; licence notices.
   - "Not available here": what a setup page (the wizard, the editor,
     Bluetooth, a device's settings, …) shows when its address is opened
     through the gateway. Nothing on it pretends to work. */

import * as hub from "../state.js";
import { escapeHtml, iconTile, listRow, screenTitle, sectionLabel, snackbar } from "../ui/shell.js";

// The hub's setup pages, as the hub version's Settings tab lists them.
const HUB_PAGES = [
  ["Remotes", "Pair a Harmony remote and set its buttons"],
  ["Bluetooth keyboard", ""],
  ["MQTT", "Home Assistant bridge"],
  ["Wi-Fi", "The network your hub joins"],
  ["Backup", "Download or restore your hub's setup"],
  ["System", "Firmware, time zone, sign-in, updates and logs"],
];

const NOTICES = [
  ["Melodious licence", "licenses/melodious-license.txt"],
  ["Material Icons licence (Apache 2.0)", "licenses/material-icons-license.txt"],
  ["Web gateway licence", "licenses/web-gateway-license.txt"],
];

export const UNAVAILABLE_TITLE = "Not available through the web gateway";

function hubSubtitle() {
  const s = hub.state;
  const g = hub.gatewayInfo;
  if (!g.live) return g.socket === "offline" ? "Gateway not connected · reconnecting" : "Connecting…";
  if (!s.configLoaded) return "Connecting…";
  if (s.configError) return `Not connected · ${s.configError.message}`;
  const c = hub.counts();
  let connection = "Not answering";
  if (s.stateFresh) connection = "Connected";
  else if (s.hubConnected) connection = "Connected · waiting for its current state";
  return [
    connection,
    `${c.activities} activit${c.activities === 1 ? "y" : "ies"}`,
    `${c.devices} device${c.devices === 1 ? "" : "s"}`,
  ].join(" · ");
}

function setupSubtitle() {
  const g = hub.gatewayInfo;
  const status = {
    ready: "Loaded",
    stale: "Kept from before: the last reload failed",
    loading: "Loading…",
    error: "Couldn't be loaded",
  }[g.configStatus] ?? g.configStatus;
  const revision = g.revision ? ` · revision ${g.revision}` : "";
  const error = g.configError?.message ? ` · ${g.configError.message}` : "";
  return `${status}${revision}${error}`;
}

export function createGatewaySettingsView(section) {
  section.innerHTML = `<div class="page" id="gatewaySettingsRoot"></div>`;
  const root = section.querySelector("#gatewaySettingsRoot");
  let shown = "";
  let reloading = false;

  function markup() {
    const s = hub.state;
    const ok = hub.gatewayInfo.live && s.configLoaded && !s.configError && s.reachable;
    return `${screenTitle("Settings")}
      <div class="m-list">${listRow({
        title: "Hub",
        subtitle: hubSubtitle(),
        leading: iconTile(ok ? "wifi" : "wifi_off", { size: 48, tone: ok ? "hub" : "" }),
        trailing: `<button type="button" class="btn btn-outlined" data-act="refresh">Refresh</button>`,
      })}</div>
      ${sectionLabel("Web gateway")}
      <div class="m-list">${listRow({
        title: "Hub setup",
        subtitle: setupSubtitle(),
        leading: iconTile("refresh"),
        trailing: `<button type="button" class="btn btn-text" data-act="reload"${reloading || !hub.gatewayInfo.live ? " disabled" : ""}>Reload</button>`,
      })}</div>
      <p class="list-note">The web gateway keeps one connection to your hub and shares it with every browser. Changes made with the remote or another app show here by themselves.</p>
      ${sectionLabel("Hub setup pages", { muted: true })}
      <div class="m-list">${HUB_PAGES.map(([title, subtitle]) => listRow({
        title,
        subtitle: subtitle ? `${subtitle} · on the hub's own web app` : "On the hub's own web app",
        leading: iconTile("settings_outlined"),
        attrs: `disabled aria-disabled="true" title="${escapeHtml(UNAVAILABLE_TITLE)}"`,
      })).join("")}</div>
      <p class="list-note">${escapeHtml(UNAVAILABLE_TITLE)}: setting up activities, devices and the hub stays on the hub's own web app. Here you control what is set up.</p>
      ${sectionLabel("Licences", { muted: true })}
      <div class="m-list">${NOTICES.map(([title, href]) => listRow({ title, href, chevron: true, attrs: 'target="_blank" rel="noopener"' })).join("")}</div>`;
  }

  function render() {
    if (section.hidden) return;
    const html = markup();
    if (html === shown) return;
    shown = html;
    root.innerHTML = html;
  }

  root.addEventListener("click", async (event) => {
    const act = event.target.closest("[data-act]")?.dataset.act;
    if (act === "refresh") {
      await hub.pollStateDigest();
      snackbar("Hub state refreshed");
    } else if (act === "reload") {
      reloading = true;
      render();
      await hub.reloadConfig();
      reloading = false;
      shown = "";
      render();
      if (hub.gatewayInfo.configStatus === "ready") snackbar("Reloaded the hub's setup");
      else snackbar(`Couldn't reload the hub's setup${hub.gatewayInfo.configError?.message ? ` — ${hub.gatewayInfo.configError.message}` : ""}`, { error: true });
    }
  });

  hub.subscribe(render);

  return {
    onShow() {
      shown = "";
      render();
    },
    onHide() {
      shown = "";
    },
  };
}

export function createUnavailableView(section) {
  section.innerHTML = `<div class="page" id="gatewayUnavailableRoot"></div>`;
  const root = section.querySelector("#gatewayUnavailableRoot");
  return {
    onShow({ title = "This page", back = "#remote", backLabel = "Go back" } = {}) {
      root.innerHTML = `<div class="m-empty">
          ${iconTile("info_outlined", { size: 64 })}
          <h2 class="m-empty-title">${escapeHtml(UNAVAILABLE_TITLE)}</h2>
          <p class="m-empty-body">${escapeHtml(title)} is part of setting up your hub. The web gateway is for control only: the remote, activities and devices. Open the hub's own web app to change the setup.</p>
          <a class="btn btn-filled" href="${escapeHtml(back)}">${escapeHtml(backLabel)}</a>
        </div>`;
    },
    onHide() {},
  };
}
