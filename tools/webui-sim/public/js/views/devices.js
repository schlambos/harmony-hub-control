/* Devices tab, the app's DevicesScreen and its device pages:
     #devices                 the list: search, + (Add a device), Tools
     #devices/lab             the IR lab (ir-lab.js)
     #devices/<id>            a device: Remote and Commands tabs; ⋮ holds
                              Edit details, its Touch screen and Delete device
     #devices/<id>/settings   power, inputs and timing (device-settings.js)
     #devices/<id>/sweep      send all commands (device-sweep.js)
   On the Commands tab, Learn a button and Import codes open sheets, and a
   command's ⋮ edits or deletes it. The remote sends straight to the device,
   outside any activity. */

import { forgetRoku, forgetSamsungTv, forgetSonos, forgetSony, forgetTv, forgetWebOsTv, getAndroidTvStatus, getConfig, getDeviceState, getHomeControlDevices, getPairing, getPluginHealth, getRemotes, getRokuStatus, getSamsungStatus, getSonosStatus, getSonyStatus, getWebOsStatus, postApiForm, postHubForm, refreshRokuApps, refreshSamsungTv, refreshSonosFavourites, refreshSonyTv, refreshWebOsTv, removeHomeControlDevice, restoreHomeControlDevice, saveActivity, saveAndroidTvDevices, saveDeviceKeys, saveDeviceScreen, saveDeviceScreenRows, saveRokuDevices, saveSonosDevices, saveSonyDevices, saveSwitch2Devices, saveWebOsDevices, saveWolDevices, forgetDenon, getDenonStatus, refreshDenon, saveDenonDevices, saveHeosDevices } from "../api.js";
import { onPairingProblems, pairingProblemsFor } from "../pairing-problems.js";
import * as hub from "../state.js";
import {
  beginSave,
  confirmDialog,
  escapeHtml,
  icon,
  iconTile,
  listRow,
  openMenu,
  openSheet,
  screenTitle,
  sectionLabel,
  setAppBar,
  snackbar,
  snackbarBusy,
  spinner,
} from "../ui/shell.js";
import { resolveSkinPowerAction } from "./control-power.js";
import { buttonPickerSheet, showCurrentRow } from "./button-picker.js";
import { openImportSheet } from "./device-import.js";
import { createDeviceSettings } from "./device-settings.js";
import { deviceBadge } from "./device-settings-model.js";
import { PAIRING_BANNER_SLOT, mountPairingBanners } from "./pairing-banner.js";
import { PAIRING_KINDS, needsPairingList, pairingFiles, pairingIsTheFix, pairingKindOf, pairingStateLabel, pairingStatus } from "./pairing-model.js";
import { pluginIdentity, pluginOutcomeText } from "./plugin-device-model.js";
import { openPairingSheet } from "./pairing-sheet.js";
import { changeNote, hubChange, openCommandSheet, openDeviceSheet, openLearnSheet, storedCommand } from "./device-sheets.js";
import { createDeviceSweep } from "./device-sweep.js";
import { createIrLab, labNote } from "./ir-lab.js";
import { androidTvDeviceSet, androidTvIdOf, isAndroidTvDevice, strandedTvs, tvStatusText } from "./androidtv-model.js";
import { controllerTypeLabel, isSwitch2Device, switch2ConfigOf, switch2DeviceSet, switch2IdOf } from "./switch2-model.js";
import { openSwitch2Sheet } from "./switch2-sheet.js";
import { isWolDevice, wolConfigOf, wolDeviceSet, wolIdOf } from "./wol-model.js";
import { openWolSheet } from "./wol-sheet.js";
import { isWebOsDevice, webOsAppsFromTv, webOsConfigOf, webOsDeviceSet, webOsIdOf, webOsInputsFromTv, webOsStatusText } from "./webos-model.js";
import { denonAvrDeviceSet, denonConfigOf, denonFavouritesFromDevice, denonHeosDeviceSet, denonIdOf, denonInputsFromDevice, denonStatusText, isDenonDevice } from "./denon-model.js";
import { openWebOsSheet } from "./webos-sheet.js";
import { isRokuDevice, rokuAppsFromRoku, rokuConfigOf, rokuDeviceSet, rokuIdOf, rokuStatusText } from "./roku-model.js";
import { openRokuSheet } from "./roku-sheet.js";
import { isSamsungDevice, samsungIdOf, samsungStatusText } from "./samsung-model.js";
import { openSamsungSheet } from "./samsung-sheet.js";
import { isSonosDevice, sonosConfigOf, sonosDeviceSet, sonosFavouritesFromSpeaker, sonosIdOf, sonosStatusText } from "./sonos-model.js";
import { openSonosSheet } from "./sonos-sheet.js";
import { isSonyDevice, sonyConfigOf, sonyDeviceSet, sonyIdOf, sonyStatusText } from "./sony-model.js";
import { openSonySheet } from "./sony-sheet.js";
import { tvInputsHint } from "./androidtv-inputs-model.js";
import { hubBtIdOf, isHubBtEntry } from "./bluetooth-model.js";
import {
  HOME_CONTROL_GROUP_LABEL,
  homeControlConfirmText,
  homeControlDevices,
  homeControlGroupNote,
  homeControlIgnored,
  homeControlSubtitle,
} from "./home-control-model.js";
import { LIMITS, deviceScreenRowEdits, deviceScreenRowError, deviceScreenRows, deviceUsage, hasPairedScreenRemote, touchScreenKeyRows, touchScreenState, withoutDeviceReferences } from "./ir-model.js";
import { describeHaDeviceState, describeTheaterLink, deviceIconName, deviceKeys, isHaCommandRedundant, isHaDevice } from "./remote-model.js";
import { openScreenIconPicker, screenIcon, screenIconTile } from "./screen-icons.js";
import {
  describe,
  flash,
  haStateStripMarkup,
  moreKeysMarkup,
  padMarkup,
  repeatCommand,
  sendCommand,
  wireKeys,
  wireMoreKeys,
} from "./remote-pad.js";

export function createDevicesView(section) {
  let page = "list"; // list · lab · device · settings · sweep
  let deviceId = "";
  let query = "";
  let tab = "remote";
  let commandQuery = "";
  let device = null;
  let keys = new Map();
  let shownKey = "";
  let shownData = null;
  let pageShown = false; // the sweep or lab page has drawn itself
  const sheets = new Set();
  let tvStatusRun = 0; // bumped to stop the network TV status refresh
  let tvStatusTimer = 0;

  section.innerHTML = `<div class="devices-root" id="devicesRoot"></div>`;
  const root = section.querySelector("#devicesRoot");

  /* Every sheet a page opens closes when the page goes. A change often
     redraws the page under the sheet, so focus goes back to the control
     that opened it as it is now (`selector`), not to the one it replaced. */
  function track(opened, selector = "") {
    sheets.add(opened);
    opened.dialog.addEventListener("close", () => {
      sheets.delete(opened);
      if (!selector || section.hidden || sheets.size) return;
      const lost = !document.activeElement || document.activeElement === document.body;
      if (lost) document.querySelector(selector)?.focus();
    });
    return opened;
  }

  function closeSheets() {
    for (const opened of sheets) opened.close();
    sheets.clear();
  }

  const banners = mountPairingBanners(root, {
    deviceIds: () => (page === "device" && deviceId ? [deviceId] : []),
    nameOf: hub.deviceName,
    focusAfter: "#deviceStatus",
    canPair: (id) => Boolean(PAIRING_KINDS[pairingKindOf(hub.deviceById(id)?.entry)]?.canPair),
    onPair: (id) => {
      const d = hub.deviceById(id);
      const opened = d ? openPairingSheet({ device: d }) : null;
      if (opened) track(opened, "[data-pairing-pair]");
    },
  });
  // The status line follows this tab's failed sends, like the banner does.
  onPairingProblems(() => {
    const kind = page === "device" && device ? pairingKindOf(device.entry) : "";
    if (kind && root.querySelector("[data-pairing-status]")) showPairingStatus(device, kind);
    if (page === "list" && !section.hidden) showPairingNeeded();
  });
  const settings = createDeviceSettings({ root, track });
  const sweep = createDeviceSweep({ root });
  const lab = createIrLab({ root });

  /* -- list ------------------------------------------------------------------- */

  function matches() {
    const q = query.trim().toLowerCase();
    return hub.devices()
      .map((d) => {
        const nameHit = !q || [d.name, d.model, d.manufacturer].some((v) => v.toLowerCase().includes(q));
        const commandHits = q ? d.commands.filter((c) => c.name.toLowerCase().includes(q)).length : 0;
        return nameHit || commandHits ? { d, commandHits } : null;
      })
      .filter(Boolean);
  }

  function rowsMarkup() {
    const rows = matches();
    if (!rows.length) {
      return `<p class="list-note">${query.trim() ? `Nothing matches “${escapeHtml(query.trim())}”.` : "No devices on this hub yet."}</p>`;
    }
    return `<div class="m-list">${rows
      .map(({ d, commandHits }) => {
        const haInfo = describeHaDeviceState(d, hub.state.haState) ?? describeTheaterLink(d, hub.state.haState);
        const subtitle = commandHits
          ? `${commandHits} matching command${commandHits === 1 ? "" : "s"}`
          : [
              haInfo ? haInfo.summary : "",
              d.model || d.manufacturer,
              `${d.commands.length} command${d.commands.length === 1 ? "" : "s"}`,
            ].filter(Boolean).join(" · ");
        const { cls: badgeCls, label: badgeLabel } = deviceBadge(d);
        const badge = `<span class="badge${badgeCls ? ` ${badgeCls}` : ""}">${badgeLabel}</span>`;
        return listRow({
          title: d.name,
          subtitle,
          leading: iconTile(deviceIconName(d)),
          trailing: badge,
          href: `#devices/${encodeURIComponent(d.id)}`,
          attrs: `aria-label="Open ${escapeHtml(d.name)}"`,
        });
      })
      .join("")}</div>`;
  }

  function renderList() {
    const s = hub.state;
    if (!s.configLoaded) {
      root.innerHTML = `<div class="m-center">${spinner("Loading devices")}</div>`;
      return;
    }
    if (s.configError) {
      root.innerHTML = `${screenTitle("Devices")}<p class="list-note">Couldn't load the hub's devices: ${escapeHtml(s.configError.message)}</p>
        <button type="button" class="btn btn-filled" data-act="retry">Try again</button>`;
      return;
    }
    const all = hub.devices();
    const commands = all.reduce((n, d) => n + d.commands.length, 0);
    const add = `<button type="button" class="icon-btn icon-btn-secondary" data-act="add-device" aria-haspopup="dialog" aria-label="Add a device" title="Add a device">${icon("add")}</button>`;
    root.innerHTML = `<div class="page">
        ${screenTitle("Devices", { action: add })}
        <div id="pairingNeeded"></div>
        <label class="search-field">${icon("search", { size: 22 })}<input type="search" id="deviceSearch" value="${escapeHtml(query)}" placeholder="Search devices or commands" aria-label="Search devices or commands"></label>
        <div id="deviceRows">${rowsMarkup()}</div>
        <div id="strandedTvs"></div>
        <div id="homeControlDevices"></div>
        <p class="list-note">Open a device to control it directly, outside any activity. Each device also has Learn a button and Import codes.</p>
        ${sectionLabel("Tools")}
        <div class="m-list">${listRow({
          title: "IR lab",
          subtitle: "A scratch device for trying codes",
          leading: iconTile("build_outlined"),
          chevron: true,
          href: "#devices/lab",
        })}</div>
        <p class="list-note">${all.length} of ${LIMITS.devices} devices · ${commands} command${commands === 1 ? "" : "s"} in all</p>
      </div>`;
    showStrandedTvs();
    showPairingNeeded();
    showHomeControlDevices();
  }

  /* Home-control devices the Logitech app added (#352). They live in the
     hub's AutomationConfig.json, not in DeviceList, so they are their own
     group with a Remove each; a removed device stays listed with Add back
     (#504). A hub without the route shows nothing, and Melodious's own Home
     Assistant devices are never here: the integration manages those. */
  let homeControlRun = 0;
  async function showHomeControlDevices() {
    const box = root.querySelector("#homeControlDevices");
    if (!box) return;
    const run = ++homeControlRun;
    let devices = [];
    try {
      devices = homeControlDevices(await getHomeControlDevices());
    } catch (_) {
      // An older hub, or one with no AutomationConfig: nothing to remove.
    }
    if (run !== homeControlRun || !box.isConnected || page !== "list") return;
    if (!devices.length) {
      box.innerHTML = "";
      return;
    }
    box.innerHTML = `${sectionLabel(HOME_CONTROL_GROUP_LABEL)}
      <div class="m-list">${devices.map((device) => listRow({
        title: device.name || device.id,
        subtitle: homeControlSubtitle(device),
        leading: iconTile("lightbulb"),
        trailing: homeControlIgnored(device)
          ? `<button type="button" class="btn btn-text" data-restore-home-control="${escapeHtml(device.id)}" aria-label="Add ${escapeHtml(device.name || device.id)} back">Add back</button>`
          : `<button type="button" class="btn btn-text" data-remove-home-control="${escapeHtml(device.id)}" aria-haspopup="dialog" aria-label="Remove ${escapeHtml(device.name || device.id)}">Remove</button>`,
      })).join("")}</div>
      <p class="list-note">${escapeHtml(homeControlGroupNote(devices))}</p>`;
  }

  async function removeHomeControl(id) {
    let devices = [];
    try {
      devices = homeControlDevices(await getHomeControlDevices());
    } catch (_) {
      // Nothing to confirm against: let the hub's own answer speak.
    }
    const device = devices.find((d) => d.id === id);
    const name = device?.name || id;
    const ok = await confirmDialog({
      title: `Remove ${name}?`,
      text: homeControlConfirmText(device ?? { id, name }),
      confirmLabel: "Remove",
      destructive: true,
    });
    if (!ok) return;
    try {
      await removeHomeControlDevice({ deviceId: id });
      snackbar(`Removed ${name}`);
    } catch (error) {
      snackbar(error.message || `Couldn't remove ${name}.`, { error: true });
    }
    if (!section.hidden && page === "list") showHomeControlDevices();
  }

  /* Add a removed device back (#504): clears its recorded removal, so the
     bridge reporting it again keeps it. No confirm sheet: removing it again
     is one tap away. References its removal cleared stay cleared. */
  async function restoreHomeControl(id) {
    let name = id;
    try {
      const device = homeControlDevices(await getHomeControlDevices()).find((d) => d.id === id);
      if (device?.name) name = device.name;
    } catch (_) {
      // Nothing to name it by: the id speaks for itself.
    }
    try {
      await restoreHomeControlDevice({ deviceId: id });
      snackbar(`Added ${name} back`);
    } catch (error) {
      snackbar(error.message || `Couldn't add ${name} back.`, { error: true });
    }
    if (!section.hidden && page === "list") showHomeControlDevices();
  }

  /* Devices that need pairing with this hub now: not paired (after a restore
     or a hub swap, say), or a send was refused for want of pairing. Each has
     Pair, or says where it pairs. A state the hub's files can't tell, or a
     Bluetooth device that only didn't connect, isn't listed, so this doesn't
     nag about a device that's only off. */
  let pairingNeededRun = 0;
  async function showPairingNeeded() {
    const run = ++pairingNeededRun;
    let list = [];
    try {
      list = needsPairingList(await getPairing());
    } catch (_) {
      // An older hub: this tab's own failures still count.
    }
    const box = root.querySelector("#pairingNeeded");
    if (run !== pairingNeededRun || !box?.isConnected || page !== "list") return;
    list = list.filter((p) => hub.deviceById(p.deviceId));
    for (const p of pairingProblemsFor(hub.devices().map((d) => d.id))) {
      if (pairingIsTheFix(p.reason) && !list.some((x) => x.deviceId === p.deviceId)) {
        list.push({ deviceId: p.deviceId, kind: pairingKindOf(hub.deviceById(p.deviceId)?.entry) || p.kind, state: "needs-attention", name: hub.deviceName(p.deviceId) });
      }
    }
    if (!list.length) {
      box.innerHTML = "";
      return;
    }
    const rows = list.map((p) => {
      const meta = PAIRING_KINDS[p.kind] ?? { label: "Pairing", canPair: false };
      const name = hub.deviceName(p.deviceId) || p.name;
      const action = meta.canPair
        ? `<button type="button" class="btn btn-text" data-pair-device="${escapeHtml(p.deviceId)}" aria-haspopup="dialog" aria-label="Pair ${escapeHtml(name)}">Pair…</button>`
        : meta.where
          ? `<a class="btn btn-text" href="${meta.where}">${escapeHtml(meta.whereLabel)}</a>`
          : "";
      return listRow({
        title: name,
        subtitle: `${meta.label} · ${pairingStateLabel(p.state)}`,
        leading: iconTile(p.kind === "bluetooth" || p.kind === "bt-keyboard" ? "bluetooth" : "tv", { size: 40 }),
        trailing: action,
      });
    }).join("");
    box.innerHTML = `<section class="pairing-needed" aria-label="Devices that need pairing">
        ${sectionLabel(list.length === 1 ? "1 device needs pairing with this hub" : `${list.length} devices need pairing with this hub`)}
        <div class="m-list">${rows}</div>
        <p class="list-note">Until it's paired again, a device ignores the hub's commands that go over the network or Bluetooth.</p>
      </section>`;
  }

  /* Network TVs the hub is still paired with that no device uses, each with
     an Unpair: where a delete whose unpair step failed is finished. A hub
     without the network TV service just shows nothing. */
  async function showStrandedTvs() {
    const box = root.querySelector("#strandedTvs");
    if (!box) return;
    let tvs = [];
    try {
      tvs = (await getAndroidTvStatus()).tvs ?? [];
    } catch (_) {
      // No service, no pairings to tidy.
    }
    if (!box.isConnected) return;
    const onHub = new Set(hub.devices().filter(isAndroidTvDevice).map((d) => androidTvIdOf(d)));
    const stranded = strandedTvs(tvs, onHub);
    box.innerHTML = stranded.length
      ? `${sectionLabel("Still paired")}
        <div class="m-list">${stranded.map((tv) => listRow({
          title: tv.name,
          subtitle: `${tv.host ? `${tv.host} · ` : ""}no device uses it`,
          leading: iconTile("tv"),
          trailing: `<button type="button" class="btn btn-text" data-unpair-tv="${escapeHtml(tv.id)}" data-unpair-name="${escapeHtml(tv.name)}">Unpair</button>`,
        })).join("")}</div>
        <p class="list-note">The hub keeps a connection to a paired TV. Unpair one you deleted; add it again to use it.</p>`
      : "";
  }

  async function unpairStrandedTv(id, name) {
    const ok = await confirmDialog({
      title: `Unpair ${name}?`,
      text: `The hub stops connecting to “${name}” and forgets its pairing. To use it again, add it as a new device.`,
      confirmLabel: "Unpair",
      destructive: true,
    });
    if (!ok) return;
    try {
      await forgetTv({ id });
      snackbar(`Unpaired ${name}`);
    } catch (error) {
      // Gone already (say, an Add a TV that was cancelled) is as good as done.
      const still = await getAndroidTvStatus().then((st) => (st.tvs ?? []).some((tv) => tv.id === id), () => true);
      if (still) snackbar(error.message || `Couldn't unpair ${name}.`, { error: true });
      else snackbar(`Unpaired ${name}`);
    }
    if (!section.hidden && page === "list") showStrandedTvs();
  }

  /* -- device page -------------------------------------------------------------- */

  function setStatus(text, kind) {
    const el = root.querySelector("#deviceStatus");
    if (!el) return;
    el.textContent = text;
    el.dataset.kind = kind ?? "";
  }

  function sendAction(action, label, el) {
    flash(el);
    const pending = sendCommand(action, { label, status: setStatus });
    const current = device;
    if (current && pluginIdentity(current) && !isSamsungDevice(current)) {
      pending.finally(() => {
        if (device === current) showPluginStatus(current);
      });
    }
    return pending;
  }

  function pressKey(entry, which, el) {
    sendAction(which === "hold" ? entry.hold : entry.press, entry.label, el);
  }

  function repeatKey(entry, el) {
    flash(el);
    return repeatCommand(entry.press, { label: entry.label, status: setStatus });
  }

  function panelSource() {
    return device && { keys, softButtons: [], devices: [device], title: device.name };
  }

  function commandRows() {
    const q = commandQuery.trim().toLowerCase();
    const haInfo = describeHaDeviceState(device, hub.state.haState) ?? describeTheaterLink(device, hub.state.haState);
    // Network TV, Switch 2 wake, hub Bluetooth keyboard and Home Assistant
    // commands are owned by their writers: no per-command Edit or Delete
    // (those go through the IR endpoints).
    const editable = !isAndroidTvDevice(device) && !isSwitch2Device(device) && !isWolDevice(device) && !isWebOsDevice(device) && !isRokuDevice(device) && !isDenonDevice(device) && !isSamsungDevice(device) && !isSonyDevice(device) && !isSonosDevice(device) &&
      !pluginIdentity(device) && !isHubBtEntry(device.entry) && !isHaDevice(device);
    const list = device.commands
      .map((c, i) => ({ c, i }))
      .filter(({ c }) => !q || c.name.toLowerCase().includes(q));
    if (!list.length) {
      return `<p class="list-note">${q ? `Nothing matches “${escapeHtml(commandQuery.trim())}”.` : "No commands yet. Learn a button or import codes."}</p>`;
    }
    return `<div class="cmd-list">${list
      .map(({ c, i }) => {
        const redundant = isHaCommandRedundant(c.name, haInfo);
        const tag = redundant
          ? `<span class="cmd-tag">Current</span>`
          : c.network ? `<span class="cmd-tag">Network</span>`
          : c.learned ? `<span class="cmd-tag">Learned</span>` : "";
        return `<div class="cmd-item${redundant ? " is-redundant" : ""}">
          <button type="button" class="cmd-row" data-cmd-device="${escapeHtml(device.id)}" data-cmd="${i}">
            <span class="cmd-name">${escapeHtml(c.name)}</span>${tag}
          </button>
          ${editable ? `<button type="button" class="icon-btn cmd-more" data-cmd-menu="${i}" aria-haspopup="menu" aria-label="More for ${escapeHtml(c.name)}">${icon("more_vert")}</button>` : ""}
        </div>`;
      })
      .join("")}</div>`;
  }

  function renderDevice() {
    const s = hub.state;
    if (!s.configLoaded) {
      root.innerHTML = `<div class="m-center">${spinner("Loading the device")}</div>`;
      return;
    }
    if (s.configError) {
      setAppBar({ title: "Device", back: "devices" });
      root.innerHTML = `<div class="page"><p class="list-note">Couldn't load the hub's devices: ${escapeHtml(s.configError.message)}</p>
        <button type="button" class="btn btn-filled" data-act="retry">Try again</button></div>`;
      return;
    }
    device = hub.deviceById(deviceId);
    if (!device) {
      setAppBar({ title: "Device", back: "devices" });
      root.innerHTML = `<p class="list-note">This device is no longer on the hub.</p>`;
      return;
    }
    keys = deviceKeys(device, hub.state.config);
    const power = powerAction();
    const powerLabel = power.kind === "device-power" ? `Send ${power.command} to ${device.name}` : `${device.name} has no power command`;
    const id = encodeURIComponent(device.id);
    setAppBar({
      title: device.name,
      back: "devices",
      actions: `<a class="icon-btn" href="#devices/${id}/settings" aria-label="${escapeHtml(device.name)} settings" title="Settings">${icon("tune_outlined")}</a>
        <button type="button" class="icon-btn icon-btn-power" data-act="device-power" aria-label="${escapeHtml(powerLabel)}" title="${escapeHtml(powerLabel)}"${power.kind === "device-power" ? "" : " disabled"}>${icon("power_settings_new")}</button>
        <button type="button" class="icon-btn" data-act="device-menu" aria-haspopup="menu" aria-expanded="false" aria-label="More options for ${escapeHtml(device.name)}" title="More options">${icon("more_vert")}</button>`,
    });
    const tabs = `<div class="seg-tabs" role="tablist" aria-label="${escapeHtml(device.name)}">
        <button type="button" role="tab" class="seg-tab" data-tab="remote" aria-selected="${tab === "remote"}">Remote</button>
        <button type="button" role="tab" class="seg-tab" data-tab="commands" aria-selected="${tab === "commands"}">Commands (${device.commands.length})</button>
      </div>`;
    const haStrip = haStateStripMarkup([device], hub.state.haState, { single: true });
    const androidtv = isAndroidTvDevice(device);
    const webos = isWebOsDevice(device);
    const roku = isRokuDevice(device);
    const denon = isDenonDevice(device);
    const samsung = isSamsungDevice(device);
    const sonos = isSonosDevice(device);
    const sony = isSonyDevice(device);
    const switch2 = isSwitch2Device(device);
    const wol = isWolDevice(device);
    const ha = isHaDevice(device);
    const s2cfg = switch2 ? switch2ConfigOf(device) : null;
    const wolCfg = wol ? wolConfigOf(device) : null;
    const webosCfg = webos ? webOsConfigOf(device) : null;
    const rokuCfg = roku ? rokuConfigOf(device) : null;
    const denonCfg = denon ? denonConfigOf(device) : null;
    const sonosCfg = sonos ? sonosConfigOf(device) : null;
    const sonyCfg = sony ? sonyConfigOf(device) : null;
    const pairKind = pairingKindOf(device.entry);
    const androidTvLine = androidtv
      ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-androidtv-status>Network TV · checking the connection…</p><div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="pair-again" aria-haspopup="dialog">Pair again…</button></div></div>`
      : webos
        ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-webos-status>LG webOS · ${escapeHtml(webOsStatusText(null, webosCfg))}</p><div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="webos-edit">${webosCfg?.paired ? "Pair / Edit" : "Pair with TV"}</button><button type="button" class="btn btn-text" data-act="webos-refresh">Refresh inputs &amp; apps</button></div></div>`
        : roku
          ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-roku-status>Roku · ${escapeHtml(rokuStatusText(null, rokuCfg))}</p><div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="roku-edit">Edit details</button><button type="button" class="btn btn-text" data-act="roku-refresh">Refresh apps</button></div></div>`
        : denon
          ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-denon-status>${denonCfg?.kind === "heos" ? "HEOS" : "Denon"} · ${escapeHtml(denonStatusText(null, denonCfg))}</p><div class="webos-status-actions"><button type="button" class="btn btn-text" data-act="denon-refresh">Refresh ${denonCfg?.kind === "heos" ? "favourites" : "inputs"}</button></div></div>`
        : sony
          ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-sony-status>Sony Bravia · ${escapeHtml(sonyStatusText(null, sonyCfg))}</p><div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="sony-edit">Edit details</button><button type="button" class="btn btn-text" data-act="sony-refresh">Refresh buttons &amp; inputs</button></div></div>`
        : samsung
          ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-samsung-status>Samsung TV · checking the connection…</p><div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="samsung-edit">Pair / Edit</button><button type="button" class="btn btn-text" data-act="samsung-refresh">Refresh state</button></div></div>`
        : sonos
          ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-sonos-status>Sonos · ${escapeHtml(sonosStatusText(null, sonosCfg))}</p><div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="sonos-edit">Edit details</button><button type="button" class="btn btn-text" data-act="sonos-refresh">Refresh favourites</button></div></div>`
        : pluginIdentity(device)
          ? `<div class="webos-status-bar"><p class="list-note androidtv-status" data-plugin-status>Plugin · checking the last outcome…</p></div>`
        : switch2
          ? `<p class="list-note s2-status">Switch 2 wake · ${escapeHtml(controllerTypeLabel(s2cfg?.pid))} · Wake only (2 s BLE beacon). Power Off is a no-op — sleep is handled by TV HDMI-CEC standby or the console itself.</p>`
          : wol
            ? `<p class="list-note wol-status">Wake on LAN · wakes ${escapeHtml(wolCfg?.mac ?? "")} over your network. There is no Off — the device sleeps on its own.</p>`
            : pairKind
              ? `<div class="webos-status-bar"><p class="list-note pairing-status" data-pairing-status>${escapeHtml(PAIRING_KINDS[pairKind].label)} · checking whether it's paired…</p>${PAIRING_KINDS[pairKind].canPair ? `<div class="webos-status-actions"><button type="button" class="btn btn-outlined" data-act="pair-again" aria-haspopup="dialog">Pair again…</button></div>` : ""}</div>`
              : "";
    const cmdTools = androidtv
      ? `<p class="list-note">A network TV's commands come with it; the hub sends them over the network.</p>`
      : isHubBtEntry(device.entry)
        ? `<p class="list-note">These commands come with the Bluetooth keyboard target; the hub sends them as Bluetooth keys. Manage it on the Bluetooth page.</p>`
      : webos
        ? `<p class="list-note">Commands are sent directly to your LG webOS TV over the LAN (Power On uses Wake-on-LAN when a MAC is configured).</p>`
        : roku
          ? `<p class="list-note">Commands are sent directly to your Roku over the LAN; app commands launch installed apps.</p>`
        : denon
          ? `<p class="list-note">Commands are sent directly to your ${denonCfg?.kind === "heos" ? "HEOS player" : "receiver"} over the LAN${denonCfg?.kind === "heos" ? "; a HEOS player has no discrete power, so Play wakes it and Stop ends an activity" : ""}.</p>`
        : sony
          ? `<p class="list-note">Commands are sent directly to your Sony Bravia TV over the LAN (discrete power, HDMI and tuner inputs, volume and mute, and every remote button).</p>`
        : samsung
          ? `<p class="list-note">Commands are sent directly to your Samsung TV over the LAN (Power On uses Wake-on-LAN when a MAC is configured).</p>`
        : sonos
          ? `<p class="list-note">Commands are sent directly to your Sonos speaker over the LAN. To start music with an activity, add Play or a Favourite as a start step; grouped transport goes to the group coordinator, volume stays on this speaker.</p>`
        : pluginIdentity(device)
          ? `<p class="list-note">Commands come from this plugin. Tap one to send it directly, outside an activity; the latest result appears above.</p>`
        : switch2
          ? `<p class="list-note">Tap <strong>Wake</strong> below to send the 2-second Bluetooth wake burst. Power Off is a no-op — sleep is handled by TV HDMI-CEC standby or the console itself.</p>`
          : wol
            ? `<p class="list-note">Tap <strong>Wake</strong> below to wake this device over your network. There is no Off — the device sleeps on its own.</p>`
            : ha
              ? `<p class="list-note">Commands for this device come from Home Assistant. Rename them there.</p>`
              : `<div class="cmd-tools">
              <button type="button" class="btn btn-outlined" data-act="learn" aria-haspopup="dialog">${icon("settings_remote_outlined", { size: 18 })}Learn a button</button>
              <button type="button" class="btn btn-outlined" data-act="import" aria-haspopup="dialog">${icon("content_paste_outlined", { size: 18 })}Import codes</button>
            </div>`;
    // What the hub believes this device is on (#307). Filled in below, once
    // the hub has answered; a device it does not track shows nothing.
    const trackedLine = `<p class="list-note" data-tracked-input hidden></p>`;
    const body = tab === "remote"
      ? `<div class="remote">
          <div class="remote-main">
            ${haStrip}
            ${trackedLine}
            ${PAIRING_BANNER_SLOT}
            <p class="remote-status" id="deviceStatus" role="status" aria-live="polite"></p>
            ${androidTvLine}
            ${tabs}
            <div class="remote-surface">${padMarkup(keys)}</div>
          </div>
          <aside class="remote-side" aria-label="More keys">${moreKeysMarkup(keys, { title: device.name })}</aside>
        </div>`
      : `<div class="page">
          ${haStrip}
          ${trackedLine}
          ${PAIRING_BANNER_SLOT}
          <p class="remote-status" id="deviceStatus" role="status" aria-live="polite"></p>
          ${androidTvLine}
          ${tabs}
          ${cmdTools}
          ${labNote(device)}
          <label class="search-field">${icon("search", { size: 22 })}<input type="search" id="commandSearch" value="${escapeHtml(commandQuery)}" placeholder="Search ${device.commands.length} commands" aria-label="Search ${device.commands.length} commands"></label>
          <div class="cmd-head">
            <p class="list-note">Tap a command to send it.</p>
            ${device.commands.length ? `<a class="btn btn-text" href="#devices/${id}/sweep">Send all…</a>` : ""}
          </div>
          <div id="commandRows">${commandRows()}</div>
        </div>`;
    root.innerHTML = body;
    showTrackedInput(device);
    if (androidtv) showAndroidTvStatus(device);
    else if (webos) showWebOsStatus(device);
    else if (roku) showRokuStatus(device);
    else if (denon) showDenonStatus(device);
    else if (samsung) showSamsungStatus(device);
    else if (sonos) showSonosStatus(device);
    else if (sony) showSonyStatus(device);
    else if (pluginIdentity(device)) showPluginStatus(device);
    else stopAndroidTvStatus();
    if (pairKind && !androidtv && !webos && !roku && !denon && !samsung && !sonos && !sony) showPairingStatus(device, pairKind);
    const side = root.querySelector(".remote-side");
    if (side) wireMoreKeys(side, { source: panelSource, send: sendAction, keyEvents: false });
  }

  /* Generic plugin result, including an HTTP status returned after the
     engine's immediate acknowledgement. Reuses the network-TV poll timer. */
  function showPluginStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-plugin-status]");
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          text = pluginOutcomeText(await getPluginHealth(), pluginIdentity(d));
        } catch (error) {
          text = error.message || "The hub's plugin service didn't answer.";
        }
        if (!live()) return;
        const next = `Plugin · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  /* What the hub believes this device is on (#307, GET /api/device-state).
     A device the hub does not track (it reports its own state, or the hub is
     older than this) shows nothing. Asked once per render: nothing here
     changes by itself, and the answer is only the hub's own record. */
  async function showTrackedInput(d) {
    const line = root.querySelector("[data-tracked-input]");
    if (!line) return;
    let tracked;
    try {
      tracked = (await getDeviceState())?.trackedInputs ?? null;
    } catch (_) {
      // An older hub has no such route: the page says nothing about it.
      return;
    }
    if (!line.isConnected || tracked == null || !Object.prototype.hasOwnProperty.call(tracked, d.id)) return;
    line.hidden = false;
    line.innerHTML = `The hub thinks this is on <strong>${escapeHtml(tracked[d.id] || "an unknown input")}</strong>. Fix it in the activity's Fix it sheet, which sends nothing.`;
  }

  /* A network TV's connection, from codex_androidtv, under its name. Power,
     volume and the connection change on the TV, not in the setup, so they
     never redraw the page: the line refreshes itself while the page shows,
     and stops once it is replaced or the section is hidden. A background tab
     skips the fetch. */
  const TV_STATUS_REFRESH_MS = 5000;

  function stopAndroidTvStatus() {
    tvStatusRun += 1;
    clearTimeout(tvStatusTimer);
    tvStatusTimer = 0;
  }

  function showAndroidTvStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-androidtv-status]");
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getAndroidTvStatus();
          const found = (st.tvs ?? []).find((tv) => tv.id === androidTvIdOf(d));
          const hint = tvInputsHint(found);
          text = tvStatusText(found) + (hint ? ` · ${hint}` : "");
        } catch (error) {
          text = error.message || "The hub's network TV service didn't answer.";
        }
        if (!live()) return;
        const next = `Network TV · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  /* Whether a Sony TV, a Bluetooth device or a keyboard target is paired with
     this hub, from the hub's files (GET /api/pairing) and this tab's failed
     sends. Asked once per render: nothing on it changes by itself. */
  async function showPairingStatus(d, kind) {
    const line = root.querySelector("[data-pairing-status]");
    let file = null;
    try {
      file = pairingFiles(await getPairing()).get(d.id) ?? null;
    } catch (_) {
      // An older hub: the tab's own failures still say something.
    }
    if (!line?.isConnected) return;
    const status = pairingStatus({ kind, file, problem: pairingProblemsFor([d.id])[0] ?? null });
    const meta = PAIRING_KINDS[kind];
    const where = meta.where ? ` <a href="${meta.where}">Pair it on the ${escapeHtml(meta.whereLabel)}</a>.` : "";
    line.innerHTML = `${escapeHtml(meta.label)} · <strong>${escapeHtml(status.label ?? pairingStateLabel(status.state))}</strong>${status.text ? ` · ${escapeHtml(status.text)}` : ""}${where}`;
  }

  function showWebOsStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-webos-status]");
    const cfg = webOsConfigOf(d);
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getWebOsStatus();
          const found = (st.tvs ?? []).find((tv) => tv.id === webOsIdOf(d));
          text = webOsStatusText(found, cfg);
        } catch (error) {
          text = error.message || "The hub's LG webOS TV service didn't answer.";
        }
        if (!live()) return;
        const next = `LG webOS · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  function showRokuStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-roku-status]");
    const cfg = rokuConfigOf(d);
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getRokuStatus();
          const found = (st.roks ?? []).find((t) => t.id === rokuIdOf(d));
          text = rokuStatusText(found, cfg);
        } catch (error) {
          text = error.message || "The hub's Roku plugin didn't answer.";
        }
        if (!live()) return;
        const next = `Roku · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  async function refreshRokuDevice(d) {
    const id = rokuIdOf(d);
    if (!id) return;
    snackbar(`Refreshing the app list from ${d.name}…`);
    try {
      const res = await refreshRokuApps({ id });
      if (!res?.ok) throw new Error(res?.error || "Could not refresh the app list.");
      const rk = res.roku;
      const cfg = rokuConfigOf(d);
      const apps = rokuAppsFromRoku(rk);
      const config = await getConfig();
      await saveRokuDevices(rokuDeviceSet(config, {
        add: {
          entity: id,
          name: cfg.name,
          ...(rk?.host ? { host: rk.host } : {}),
          ...(rk?.mac ? { mac: rk.mac } : {}),
          ...(apps.length ? { apps } : {}),
        },
      }));
      await hub.refreshConfig();
      snackbar(`Updated ${d.name} (${apps.length} app${apps.length === 1 ? "" : "s"})`);
    } catch (error) {
      snackbar(error.message || "Could not refresh the app list.", { error: true });
    }
  }

  function showSonosStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-sonos-status]");
    const cfg = sonosConfigOf(d);
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getSonosStatus();
          const found = (st.sonos ?? []).find((t) => t.id === sonosIdOf(d));
          text = sonosStatusText(found, cfg);
        } catch (error) {
          text = error.message || "The hub's Sonos plugin didn't answer.";
        }
        if (!live()) return;
        const next = `Sonos · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  async function refreshSonosDevice(d) {
    const id = sonosIdOf(d);
    if (!id) return;
    snackbar(`Refreshing the Favourites list from ${d.name}…`);
    try {
      const res = await refreshSonosFavourites({ id });
      if (!res?.ok) throw new Error(res?.error || "Could not refresh the Favourites list.");
      const sn = res.sonos;
      const cfg = sonosConfigOf(d);
      const favs = sonosFavouritesFromSpeaker(sn);
      const config = await getConfig();
      await saveSonosDevices(sonosDeviceSet(config, {
        add: {
          entity: id,
          name: cfg.name,
          ...(sn?.host ? { host: sn.host } : {}),
          ...(favs.length ? { favourites: favs } : {}),
        },
      }));
      await hub.refreshConfig();
      snackbar(`Updated ${d.name} (${favs.length} Favourite${favs.length === 1 ? "" : "s"})`);
    } catch (error) {
      snackbar(error.message || "Could not refresh the Favourites list.", { error: true });
    }
  }

  async function refreshWebOsDevice(d) {
    const id = webOsIdOf(d);
    if (!id) return;
    const endBusy = snackbarBusy(`Refreshing inputs and apps from ${d.name}…`);
    try {
      const res = await refreshWebOsTv({ id });
      if (!res?.ok) throw new Error(res?.error || "Could not refresh from the TV.");
      const tv = res.tv;
      const cfg = webOsConfigOf(d);
      const inputs = webOsInputsFromTv(tv);
      const apps = webOsAppsFromTv(tv);
      const config = await getConfig();
      await saveWebOsDevices(webOsDeviceSet(config, {
        add: {
          entity: id,
          name: cfg.name,
          host: tv?.host || cfg.host,
          mac: tv?.mac || cfg.mac,
          paired: Boolean(tv?.paired ?? cfg.paired),
          ...(inputs.length ? { inputs } : {}),
          ...(apps.length ? { apps } : {}),
        },
      }));
      await hub.refreshConfig();
      snackbar(`Updated ${d.name} (${inputs.length} HDMI input${inputs.length === 1 ? "" : "s"}, ${apps.length} app${apps.length === 1 ? "" : "s"})`);
    } catch (error) {
      snackbar(error.message || "Could not refresh inputs and apps.", { error: true });
    } finally {
      endBusy();
    }
  }

  function showDenonStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-denon-status]");
    const cfg = denonConfigOf(d);
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getDenonStatus();
          const found = (st.devices ?? []).find((t) => t.id === denonIdOf(d));
          text = denonStatusText(found, cfg);
        } catch (error) {
          text = error.message || "The hub's Denon plugin didn't answer.";
        }
        if (!live()) return;
        const next = `${cfg?.kind === "heos" ? "HEOS" : "Denon"} · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  function showSamsungStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-samsung-status]");
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getSamsungStatus();
          const found = (st.tvs ?? []).find((tv) => tv.id === samsungIdOf(d));
          text = samsungStatusText(found, null);
        } catch (error) {
          text = error.message || "The hub's Samsung TV plugin didn't answer.";
        }
        if (!live()) return;
        const next = `Samsung TV · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  async function refreshDenonDevice(d) {
    const id = denonIdOf(d);
    if (!id) return;
    const cfg = denonConfigOf(d);
    const isHeos = cfg?.kind === "heos";
    snackbar(`Refreshing ${isHeos ? "favourites" : "inputs"} from ${d.name}…`);
    try {
      const res = await refreshDenon({ id });
      if (!res?.ok) throw new Error(res?.error || `Could not refresh from ${d.name}.`);
      const dev = res.device;
      const config = await getConfig();
      const add = {
        entity: id,
        name: cfg.name,
        ...(cfg.manufacturer ? { manufacturer: cfg.manufacturer } : {}),
        ...(cfg.model ? { model: cfg.model } : {}),
        ...(isHeos
          ? { favourites: denonFavouritesFromDevice(dev) }
          : { inputs: denonInputsFromDevice(dev) }),
      };
      if (isHeos) await saveHeosDevices(denonHeosDeviceSet(config, { add }));
      else await saveDenonDevices(denonAvrDeviceSet(config, { add }));
      await hub.refreshConfig();
      snackbar(`Updated ${d.name}`);
    } catch (error) {
      snackbar(error.message || "Could not refresh from the device.", { error: true });
    }
  }

  async function refreshSamsungDevice(d) {
    const id = samsungIdOf(d);
    if (!id) return;
    snackbar(`Refreshing ${d.name}…`);
    try {
      const res = await refreshSamsungTv({ id });
      if (!res?.ok) throw new Error(res?.error || "Could not refresh from the TV.");
      snackbar(`Updated ${d.name}`);
    } catch (error) {
      snackbar(error.message || "Could not refresh from the TV.", { error: true });
    }
  }

  function showSonyStatus(d) {
    stopAndroidTvStatus();
    const run = tvStatusRun;
    const line = root.querySelector("[data-sony-status]");
    const cfg = sonyConfigOf(d);
    const live = () => run === tvStatusRun && line?.isConnected && !section.hidden;
    const tick = async () => {
      if (!live()) return;
      if (!document.hidden) {
        let text;
        try {
          const st = await getSonyStatus();
          const found = (st.tvs ?? []).find((tv) => tv.id === sonyIdOf(d));
          text = sonyStatusText(found, cfg);
        } catch (error) {
          text = error.message || "The hub's Sony Bravia plugin didn't answer.";
        }
        if (!live()) return;
        const next = `Sony Bravia · ${text}`;
        if (line.textContent !== next) line.textContent = next;
      }
      tvStatusTimer = setTimeout(tick, TV_STATUS_REFRESH_MS);
    };
    tick();
  }

  async function refreshSonyDevice(d) {
    const id = sonyIdOf(d);
    if (!id) return;
    snackbar(`Refreshing buttons and inputs from ${d.name}…`);
    try {
      const res = await refreshSonyTv({ id });
      if (!res?.ok) throw new Error(res?.error || "Could not refresh from the TV.");
      const tv = res.sony;
      const count = Array.isArray(tv?.inputs) ? tv.inputs.length : (tv?.inputCount ?? 0);
      snackbar(`Updated ${d.name} (${count} input${count === 1 ? "" : "s"} relearned)`);
    } catch (error) {
      snackbar(error.message || "Could not refresh buttons and inputs.", { error: true });
    }
  }

  /* What a page shows of the setup: a redraw only when it changes, so a
     refresh for something else leaves the page (and its search) alone. */
  function pageData() {
    if (page === "list") {
      return JSON.stringify(hub.devices().map((d) => [
        d.id,
        d.name,
        d.model,
        d.manufacturer,
        d.isBluetooth,
        d.isHa,
        d.isNetwork,
        d.commands.length,
        (describeHaDeviceState(d, hub.state.haState) ?? describeTheaterLink(d, hub.state.haState))?.summary ?? "",
      ]));
    }
    if (page === "device") {
      const d = hub.deviceById(deviceId);
      return JSON.stringify([
        d?.entry ?? null,
        d ? (describeHaDeviceState(d, hub.state.haState) ?? describeTheaterLink(d, hub.state.haState)) : null,
      ]);
    }
    return hub.state.config;
  }

  function render() {
    const s = hub.state;
    if (page === "settings") return; // it keeps its own copy and unsaved edits
    const key = JSON.stringify([page, deviceId, tab, s.configLoaded, Boolean(s.configError)]);
    const data = pageData();
    if (key === shownKey && data === shownData) return;
    shownKey = key;
    shownData = data;
    if (page === "list") {
      setAppBar(null);
      renderList();
      return;
    }
    if (page === "device") {
      renderDevice();
      banners.update();
      return;
    }
    // The sweep and the lab draw themselves once the setup is in.
    if (!s.configLoaded) {
      root.innerHTML = `<div class="m-center">${spinner("Loading")}</div>`;
      return;
    }
    if (s.configError) {
      root.innerHTML = `<div class="page"><p class="list-note">Couldn't load the hub's devices: ${escapeHtml(s.configError.message)}</p>
        <button type="button" class="btn btn-filled" data-act="retry">Try again</button></div>`;
      return;
    }
    const pageView = page === "sweep" ? sweep : lab;
    if (pageShown) pageView.refresh();
    else {
      pageShown = true;
      pageView.show(deviceId);
    }
  }

  function openMoreKeys() {
    track(openSheet({
      label: "More keys",
      render: (content) => {
        content.innerHTML = moreKeysMarkup(keys, { title: device.name });
        wireMoreKeys(content, { source: panelSource, send: sendAction, onPress: pressKey, onRepeat: repeatKey });
      },
    }));
  }

  /* The device's first power command by name (PowerOff, standby, a toggle),
     the same key the hub's own remote page and the app use. */
  function powerAction() {
    return resolveSkinPowerAction({
      mode: "devices",
      currentActivityId: hub.state.currentId,
      selectedDeviceId: device.id,
      deviceCommands: device.commands,
      deviceEntry: device.entry,
    });
  }

  function powerDevice() {
    if (!device) return;
    const action = powerAction();
    if (action.kind !== "device-power") {
      snackbar(`${device.name} has no power command`, { error: true });
      return;
    }
    sendAction({ deviceId: action.deviceId, command: action.command, functionId: action.functionId }, "Power");
  }

  /* -- delete ---------------------------------------------------------------------- */

  function stillUsed(d, uses) {
    return confirmDialog({
      title: `${d.name} is still in use`,
      text: `This device is still used by ${uses.join(", ")}. Remove it from there first — in the activity's devices or buttons, or the home-control buttons — then delete it.`,
      confirmLabel: "OK",
      cancel: false,
    });
  }

  /* The hub refuses to delete a device that activities or button maps still
     name (their later saves would fail validation). Say plainly where a real
     use is, or first drop the references nobody can see in an editor — the
     device's own remote screens, start/end steps and sequence steps naming
     it (#469) — through the activity save. */
  async function deleteDevice(d) {
    const early = deviceUsage(hub.state.config, d.id);
    if (early.uses.length) {
      await stillUsed(d, early.uses);
      return;
    }
    const cleansUp = early.ownMaps > 0 || early.cleanable.length > 0;
    const ok = await confirmDialog({
      title: `Delete ${d.name}?`,
      text: `Permanently removes “${d.name}”, all of its learned commands and its device screen on the remote from the hub.` +
        (cleansUp ? " Start/end steps and sequence steps that send it commands are removed too." : ""),
      confirmLabel: "Delete",
      destructive: true,
    });
    if (!ok) return;
    const endBusy = snackbarBusy(`Deleting ${d.name}…`);
    try {
      // The hub's own copy decides, not the one on screen.
      const config = await getConfig();
      const usage = deviceUsage(config, d.id);
      if (usage.uses.length) {
        await stillUsed(d, usage.uses);
        return;
      }
      let saved = null;
      const stripped = withoutDeviceReferences(config, d.id);
      const listsChanged = JSON.stringify([stripped.activityList, stripped.mapList, stripped.functionList]) !==
        JSON.stringify([config.activityList, config.mapList, config.functionList]);
      if (listsChanged) {
        saved = await saveActivity({
          baseRevision: config.revision,
          activityList: stripped.activityList,
          mapList: stripped.mapList,
          functionList: stripped.functionList,
        });
      }
      try {
        if (isAndroidTvDevice(d)) {
          // The writer owns network TVs: save the set without it. Unpairing
          // comes after, outside this rollback: the device is gone by then.
          await saveAndroidTvDevices(androidTvDeviceSet(config, { remove: androidTvIdOf(d) }));
        } else if (isWebOsDevice(d)) {
          await saveWebOsDevices(webOsDeviceSet(config, { remove: webOsIdOf(d) }));
        } else if (isSonosDevice(d)) {
          await saveSonosDevices(sonosDeviceSet(config, { remove: sonosIdOf(d) }));
        } else if (isSonyDevice(d)) {
          await saveSonyDevices(sonyDeviceSet(config, { remove: sonyIdOf(d) }));
        } else if (isRokuDevice(d)) {
          await saveRokuDevices(rokuDeviceSet(config, { remove: rokuIdOf(d) }));
        } else if (isSwitch2Device(d)) {
          await saveSwitch2Devices(switch2DeviceSet(config, { remove: switch2IdOf(d) }));
        } else if (isWolDevice(d)) {
          await saveWolDevices(wolDeviceSet(config, { remove: wolIdOf(d) }));
        } else if (isHubBtEntry(d.entry)) {
          // The writer owns it too; the saved Bluetooth target stays.
          await postApiForm("/api/bt-harmony-device", { deviceId: hubBtIdOf(d), publish: "0" });
        } else {
          await postHubForm("/ir/delete-device", { deviceId: d.id });
        }
      } catch (error) {
        // The device stays: give it back the screens and steps taken off it.
        if (saved) {
          const back = await saveActivity({
            baseRevision: saved.revision,
            activityList: config.activityList,
            mapList: config.mapList,
            functionList: config.functionList,
          }).then(() => true, () => false);
          error.message = `${error.message} ${back
            ? "The steps and screens removed for the delete are back as they were."
            : "Those steps and screens were removed and couldn't be put back."}`;
        }
        throw error;
      } finally {
        await hub.refreshConfig().catch(() => {});
      }
      const unpairError = isAndroidTvDevice(d)
        ? await forgetTv({ id: androidTvIdOf(d) }).then(() => null, (error) => error)
        : isWebOsDevice(d)
          ? await forgetWebOsTv({ id: webOsIdOf(d) }).then(() => null, (error) => error)
          : isSonosDevice(d)
            ? await forgetSonos({ id: sonosIdOf(d) }).then(() => null, (error) => error)
          : isSonyDevice(d)
            ? await forgetSony({ id: sonyIdOf(d) }).then(() => null, (error) => error)
          : isRokuDevice(d)
            ? await forgetRoku({ id: rokuIdOf(d) }).then(() => null, (error) => error)
          : isDenonDevice(d)
            ? await forgetDenon({ id: denonIdOf(d) }).then(() => null, (error) => error)
            : null;
      if (unpairError) {
        // Half done: say so, and leave the device list's Unpair to finish it.
        snackbar(`Deleted ${d.name}, but the hub couldn't unpair the TV (${unpairError.message || "no answer"}). Unpair it from Devices.`, { error: true });
      } else {
        snackbar(`Deleted ${d.name}`);
      }
      if (!section.hidden && page === "device" && deviceId === d.id) location.hash = "#devices";
      else if (!section.hidden && page === "list") showStrandedTvs();
    } catch (error) {
      snackbar(error.message || "Delete failed.", { error: true });
    } finally {
      endBusy();
    }
  }

  async function deleteCommand(d, name) {
    const ok = await confirmDialog({
      title: `Delete “${name}”?`,
      text: `Removes the “${name}” command from ${d.name}.`,
      confirmLabel: "Delete",
      destructive: true,
    });
    if (!ok) return;
    try {
      const result = await hubChange("/ir/delete-command", { deviceId: d.id, command: name }, () => !storedCommand(d.id, name));
      snackbar(changeNote(result, `Deleted “${name}”`));
    } catch (error) {
      snackbar(error.message || "Delete failed.", { error: true });
    }
  }

  /* -- menus ------------------------------------------------------------------------- */

  /* -- Touch screen ------------------------------------------------------------------ */

  const screenSyncNote = "A remote with a screen picks up changes on its next sync.";

  /* The hub builds the screen from the device's commands: hard keys for the
     ones named like them, every other command on screen. The Touch pulls
     the change by itself. */
  async function saveTouchScreen(d, remove) {
    if (remove && touchScreenKeyRows(hub.state.config, d.id).some((row) => row.overridden)) {
      if (!await confirmDialog({
        title: "Remove remote screen?",
        text: `This removes your key choices for ${d.name}.`,
        confirmLabel: "Remove remote screen",
        destructive: true,
      })) return;
    }
    // The hub reloads its engine for this: busy until it answers (#310).
    const endBusy = snackbarBusy(remove
      ? `Removing ${d.name}'s remote screen… about 20 seconds`
      : `Building ${d.name}'s remote screen… about 20 seconds`);
    try {
      const result = await saveDeviceScreen({ deviceId: d.id, remove });
      await hub.refreshConfig().catch(() => {});
      if (!result.changed) {
        snackbar(remove ? `${d.name} has no remote screen` : `${d.name}'s remote screen is already up to date`);
      } else if (remove) {
        snackbar(`Removed ${d.name}'s remote screen. Remotes with a screen pick this up by themselves.`);
      } else {
        const keys = result.hardKeys?.length ?? 0;
        const onScreen = result.onScreen ?? 0;
        snackbar(`${d.name}'s remote screen: ${keys} hard key${keys === 1 ? "" : "s"}, ${onScreen} on-screen button${onScreen === 1 ? "" : "s"}. Remotes with a screen pick it up by themselves.`);
      }
    } catch (error) {
      snackbar(error.message || "The remote screen was not saved.", { error: true });
    } finally {
      endBusy();
    }
  }

  /* `busy: false` when a sheet shows the busy state itself (beginSave). */
  async function saveTouchKeys(d, options, onError = (message) => snackbar(message, { error: true }), { busy = true } = {}) {
    const endBusy = busy
      ? snackbarBusy(options.reset ? `Resetting ${d.name}'s keys… about 20 seconds` : `Saving ${d.name}'s remote screen keys… about 20 seconds`)
      : () => {};
    try {
      const result = await saveDeviceKeys({ deviceId: d.id, ...options });
      await hub.refreshConfig().catch(() => {});
      snackbar(result.changed
        ? `${options.reset ? "Keys reset." : "Remote screen keys saved."} ${screenSyncNote}`
        : "Remote screen keys are already up to date.");
      return true;
    } catch (error) {
      onError(error.message || "The remote screen keys were not saved.");
      return false;
    } finally {
      endBusy();
    }
  }

  async function resetTouchKeys(d) {
    if (await confirmDialog({
      title: "Reset keys to default?",
      text: `This removes your key choices for ${d.name}.`,
      confirmLabel: "Reset keys to default",
      destructive: true,
    })) await saveTouchKeys(d, { reset: true });
  }

  function openTouchKeys(d) {
    const rows = touchScreenKeyRows(hub.state.config, d.id);
    const changes = new Map();
    const current = (row) => changes.has(row.key) ? changes.get(row.key) : row.command;
    track(openSheet({
      label: "Remote screen keys",
      render(content, close) {
        content.innerHTML = `<div class="pick-top">
            <div class="pick-head">
              <h2 class="sheet-title" tabindex="-1" autofocus>Remote screen keys</h2>
              <button type="button" class="btn btn-filled btn-sm" data-save-screen-keys>Done</button>
            </div>
            <p class="pick-now">${screenSyncNote}</p>
            <p class="pick-now" role="alert" data-screen-key-error hidden></p>
            <p class="pick-now" role="status" data-saving-note hidden></p>
          </div>
          <div class="m-list" data-screen-key-list></div>`;
        const list = content.querySelector("[data-screen-key-list]");
        function drawRows() {
          list.innerHTML = rows.map((row) => listRow({
            title: row.label,
            subtitle: current(row) ?? "Unassigned",
            chevron: true,
            attrs: `data-screen-key="${row.key}"`,
          })).join("");
        }

        content.addEventListener("click", async (event) => {
          const done = event.target.closest("[data-save-screen-keys]");
          if (done) {
            if (changes.size === 0) return close();
            const errorNote = content.querySelector("[data-screen-key-error]");
            errorNote.hidden = true;
            const endBusy = beginSave(content, { button: done });
            if (await saveTouchKeys(d, { changes }, (message) => {
              errorNote.textContent = message;
              errorNote.hidden = false;
            }, { busy: false })) close();
            else {
              endBusy();
              done.focus();
            }
            return;
          }
          const key = event.target.closest("[data-screen-key]")?.dataset.screenKey;
          const row = rows.find((r) => r.key === key);
          if (!row) return;
          let choice;
          let donePicking = false;
          const selected = () => choice === undefined ? current(row) : choice;
          const picker = track(openSheet({
            ...buttonPickerSheet({
              label: row.label,
              tabs: [{ id: "press" }],
              chips: [{ id: d.id, label: d.name }],
              startChip: () => d.id,
              now: () => `Now: ${selected() ?? "Unassigned"}`,
              canClear: () => choice !== null,
              canUndo: () => choice !== undefined,
              rows: () => d.commands.map((command) => ({
                label: command.name,
                current: selected() === command.name,
                pick: () => { choice = command.name; },
              })),
              extraRows: () => [],
              onClear: () => { choice = null; },
              onUndo: () => { choice = undefined; },
              onDone: () => { donePicking = true; },
            }),
            onClose: () => {
              if (donePicking && choice !== undefined) {
                changes.set(key, choice);
                drawRows();
              }
              content.querySelector(`[data-screen-key="${key}"]`)?.focus();
            },
          }));
          showCurrentRow(picker.content);
        });
        drawRows();
      },
    }), "[data-act='device-menu']");
  }

  /* The rows of a device's screen: name, icon, place and hidden (#310).
     Saves through /api/device-screen, which rebuilds the screen from the
     device's commands and applies the edits, so a Home Assistant push or a
     rebuild keeps them. */
  function openTouchRows(d) {
    let rows = deviceScreenRows(hub.state.config, d.id).map((row) => ({ ...row }));
    let draft = null; // the row being edited, until Done keeps it
    let editing = -1;
    let saving = false;
    track(openSheet({
      label: "Remote screen rows",
      render(content, close) {
        content.innerHTML = `<div class="pick-top">
            <div class="pick-head">
              <h2 class="sheet-title" tabindex="-1" autofocus>Remote screen rows</h2>
              <button type="button" class="btn btn-filled btn-sm" data-save-screen-rows>Done</button>
            </div>
            <p class="pick-now">${screenSyncNote}</p>
            <p class="pick-now" role="alert" data-screen-row-error hidden></p>
            <p class="pick-now" role="status" data-saving-note hidden></p>
          </div>
          <div data-screen-row-body></div>`;
        const body = content.querySelector("[data-screen-row-body]");
        const errorNote = content.querySelector("[data-screen-row-error]");

        function showError(message) {
          errorNote.textContent = message ?? "";
          errorNote.hidden = !message;
        }

        function drawList() {
          showError(null);
          body.innerHTML = rows.length
            ? `<div class="m-list">${rows.map((row, i) => `<div class="m-row touch-row${row.hidden ? " is-locked" : ""}">
                  <button type="button" class="touch-main" data-row-edit="${i}" aria-haspopup="dialog">
                    ${screenIconTile(row.functionId)}
                    <span class="m-row-text">
                      <span class="m-row-title">${escapeHtml(row.text)}</span>
                      <span class="m-row-sub">${escapeHtml(row.commandName)}${row.hidden ? " · hidden" : ""}</span>
                    </span>
                  </button>
                  <span class="touch-move">
                    <button type="button" class="icon-btn" data-row-move="${i}" data-step="-1" aria-label="${escapeHtml(`Move ${row.text} up`)}"${i > 0 && !row.hidden ? "" : " disabled"}>${icon("keyboard_arrow_up")}</button>
                    <button type="button" class="icon-btn" data-row-move="${i}" data-step="1" aria-label="${escapeHtml(`Move ${row.text} down`)}"${i < rows.length - 1 && !row.hidden ? "" : " disabled"}>${icon("keyboard_arrow_down")}</button>
                  </span>
                </div>`).join("")}</div>`
            : `<p class="list-note">This screen has no rows yet.</p>`;
        }

        function drawEdit(name) {
          body.innerHTML = `<div class="pick-meta">
              <div class="wiz-field">
                <label for="screenRowName">Name on the remote</label>
                <input id="screenRowName" maxlength="64" autocomplete="off" value="${escapeHtml(name ?? draft.text)}">
              </div>
              <div class="wiz-field">
                <span class="wiz-label" id="screenRowIconLabel">Icon on the remote</span>
                <button type="button" class="btn btn-outlined touch-icon" data-row-icon aria-labelledby="screenRowIconLabel">
                  <span data-row-icon-tile></span><span data-row-icon-name></span>
                </button>
              </div>
              <label class="m-row ds-switch">
                <span class="m-row-text"><span class="ds-title">Keep this row off the screen</span>
                  <span class="m-row-sub">A hidden row comes back when you show it again.</span></span>
                <input type="checkbox" role="switch" class="m-switch" data-row-hidden aria-label="Keep this row off the screen"${draft.hidden ? " checked" : ""}>
              </label>
              <p class="wiz-hint">Sends ${escapeHtml(draft.commandName)}.</p>
              <div class="actions">
                <button type="button" class="btn btn-text" data-row-back>Back</button>
                <button type="button" class="btn btn-filled" data-row-done>Done</button>
              </div>
            </div>`;
          const tile = body.querySelector("[data-row-icon-tile]");
          tile.innerHTML = screenIconTile(draft.functionId);
          const chosen = screenIcon(draft.functionId);
          body.querySelector("[data-row-icon-name]").textContent = chosen ? `${chosen.name} (${chosen.id})` : "No icon";
          body.querySelector("#screenRowName").focus();
        }

        content.addEventListener("click", async (event) => {
          if (event.target.closest("[data-save-screen-rows]")) {
            if (saving) return;
            const problem = deviceScreenRowError(rows);
            if (problem) return showError(problem);
            saving = true;
            showError(null);
            // Busy for the whole save: the hub reloads its engine, about 20 s (#310).
            const endBusy = beginSave(content, { button: event.target.closest("[data-save-screen-rows]") });
            try {
              const result = await saveDeviceScreenRows({ deviceId: d.id, rows: deviceScreenRowEdits(rows) });
              await hub.refreshConfig().catch(() => {});
              snackbar(result.changed
                ? `Remote screen rows saved. ${screenSyncNote}`
                : "Remote screen rows are already up to date.");
              close();
            } catch (error) {
              saving = false;
              endBusy();
              showError(error.message || "The remote screen rows were not saved.");
            }
            return;
          }
          if (draft) {
            if (event.target.closest("[data-row-icon]")) {
              // Keep what was typed when the icon changes.
              const name = body.querySelector("#screenRowName")?.value;
              openScreenIconPicker({
                current: draft.functionId,
                onPick: (id) => {
                  draft.functionId = id;
                  drawEdit(name);
                },
              });
              return;
            }
            if (event.target.closest("[data-row-done]")) {
              const next = {
                ...draft,
                text: String(body.querySelector("#screenRowName")?.value ?? draft.text).replace(/\s+/g, " ").trim(),
                hidden: Boolean(body.querySelector("[data-row-hidden]")?.checked),
              };
              const problem = deviceScreenRowError([next]);
              if (problem) return showError(problem);
              rows[editing] = next;
            } else if (!event.target.closest("[data-row-back]")) {
              return;
            }
            draft = null;
            editing = -1;
            drawList();
            return;
          }
          const edit = event.target.closest("[data-row-edit]");
          if (edit) {
            editing = Number(edit.dataset.rowEdit);
            draft = { ...rows[editing] };
            drawEdit();
            return;
          }
          const move = event.target.closest("[data-row-move]");
          if (move) {
            const at = Number(move.dataset.rowMove);
            const to = at + Number(move.dataset.step);
            if (to < 0 || to >= rows.length) return;
            const [moved] = rows.splice(at, 1);
            rows.splice(to, 0, moved);
            drawList();
          }
        });

        drawList();
      },
    }), "[data-act='device-menu']");
  }

  /* A hub set up offline has no Touch map to copy, but the hub builds the
     screen from nothing for a paired screen remote (#297). Ask the radio
     only when the maps can't tell; once one is seen, keep it. */
  let screenRemotePaired = false;
  async function checkScreenRemote(d) {
    if (screenRemotePaired || touchScreenState(hub.state.config, d.id) !== "no-touch") return;
    try {
      screenRemotePaired = hasPairedScreenRemote((await getRemotes())?.reply);
    } catch (_) {
      // No answer: the menu stays as the maps say.
    }
  }

  function touchScreenItems(d) {
    const screen = touchScreenState(hub.state.config, d.id, { screenRemotePaired });
    if (screen === "none") return [{ id: "screen-make", label: "Make remote screen", icon: "settings_remote_outlined" }];
    /* A managed device (Home Assistant and friends) keeps its screen from
       the integration push, but the hub accepts row and key edits for it (#310):
       offer them whenever the device has a screen with rows. */
    if (screen === "managed" && deviceScreenRows(hub.state.config, d.id).length) {
      return [
        { id: "screen-rows", label: "Remote screen rows", icon: "menu" },
        { id: "screen-keys", label: "Remote screen keys", icon: "settings_remote_outlined" },
        { id: "screen-reset-keys", label: "Reset keys to default", icon: "refresh" },
      ];
    }
    if (screen === "made") {
      return [
        { id: "screen-make", label: "Rebuild remote screen", icon: "refresh" },
        { id: "screen-rows", label: "Remote screen rows", icon: "menu" },
        { id: "screen-keys", label: "Remote screen keys", icon: "settings_remote_outlined" },
        { id: "screen-reset-keys", label: "Reset keys to default", icon: "refresh" },
        { id: "screen-remove", label: "Remove remote screen", icon: "remove" },
      ];
    }
    return [];
  }

  async function openDeviceMenu(anchor) {
    const d = device;
    await checkScreenRemote(d);
    if (device !== d || page !== "device" || section.hidden) return;
    openMenu({
      anchor,
      label: `${d.name} options`,
      items: [
        ...(pluginIdentity(d) && !isSamsungDevice(d)
          ? [{ id: "plugin-edit", label: "Edit in Plugins", icon: "edit_outlined" }]
          : [{ id: "edit", label: "Edit details", icon: "edit_outlined" }]),
        ...touchScreenItems(d),
        // Generic plugin devices have no removal route yet; unpairing a
        // Samsung TV lives in its Edit sheet instead.
        ...(isSamsungDevice(d) || pluginIdentity(d) ? [] : [{ id: "delete", label: "Delete device", icon: "delete_outlined", destructive: true }]),
      ],
      onSelect: (choice) => {
        if (choice === "plugin-edit") {
          location.hash = "#plugins";
          return;
        }
        if (choice === "edit") {
          track(
            isSwitch2Device(d)
              ? openSwitch2Sheet({ device: d })
              : isWolDevice(d)
                ? openWolSheet({ device: d })
                : isWebOsDevice(d)
                  ? openWebOsSheet({ device: d })
                  : isRokuDevice(d)
                    ? openRokuSheet({ device: d })
                  : isSonyDevice(d)
                    ? openSonySheet({ device: d })
                  : isSamsungDevice(d)
                    ? openSamsungSheet({ device: d })
                    : isSonosDevice(d)
                      ? openSonosSheet({ device: d })
                  : openDeviceSheet({ device: d }),
            "[data-act='device-menu']",
          );
        }
        else if (choice === "screen-make") saveTouchScreen(d, false);
        else if (choice === "screen-rows") openTouchRows(d);
        else if (choice === "screen-keys") openTouchKeys(d);
        else if (choice === "screen-reset-keys") resetTouchKeys(d);
        else if (choice === "screen-remove") saveTouchScreen(d, true);
        else if (choice === "delete") deleteDevice(d);
      },
    });
  }

  function openCommandMenu(anchor, command) {
    const d = device;
    openMenu({
      anchor,
      label: command.name,
      // A command sent over the network (a Roku's, say) has no IR code to
      // edit: saving one would turn it into an IR command (#324). Delete it
      // and learn or import an IR code to replace it on purpose.
      items: [
        ...(command.network ? [] : [{ id: "edit", label: "Edit", icon: "edit_outlined" }]),
        { id: "delete", label: "Delete", icon: "delete_outlined", destructive: true },
      ],
      onSelect: (choice) => {
        if (choice === "edit") track(openCommandSheet({ device: d, command }), "#commandSearch");
        else if (choice === "delete") deleteCommand(d, command.name);
      },
    });
  }

  /* -- events ------------------------------------------------------------------- */

  wireKeys(root, {
    keyFor: (k) => (page === "device" ? keys.get(k) ?? null : null),
    onPress: pressKey,
    onRepeat: repeatKey,
    onPreview: (entry) => {
      if (entry) setStatus(describe(entry.label, entry.press), "preview");
    },
  });

  root.addEventListener("click", (event) => {
    if (page !== "settings" && event.target.closest("[data-act='retry']")) {
      hub.reloadConfig();
      return;
    }
    if (page === "list") {
      const removeHome = event.target.closest("[data-remove-home-control]");
      if (removeHome) {
        removeHomeControl(removeHome.dataset.removeHomeControl);
        return;
      }
      const restoreHome = event.target.closest("[data-restore-home-control]");
      if (restoreHome) {
        restoreHomeControl(restoreHome.dataset.restoreHomeControl);
        return;
      }
      const unpair = event.target.closest("[data-unpair-tv]");
      if (unpair) {
        unpairStrandedTv(unpair.dataset.unpairTv, unpair.dataset.unpairName);
        return;
      }
      const pairButton = event.target.closest("[data-pair-device]");
      if (pairButton) {
        const d = hub.deviceById(pairButton.dataset.pairDevice);
        const opened = d ? openPairingSheet({ device: d, onDone: () => showPairingNeeded() }) : null;
        if (opened) track(opened, `[data-pair-device="${pairButton.dataset.pairDevice}"]`);
        return;
      }
      const act = event.target.closest("[data-act]")?.dataset.act;
      if (act === "add-device") {
        track(openDeviceSheet({
          onDone: (added) => {
            if (added && !section.hidden) location.hash = `#devices/${encodeURIComponent(added.id)}`;
          },
        }), "[data-act='add-device']");
      }
      return;
    }
    if (page !== "device" || !device || event.target.closest(".remote-side")) return;
    const tabBtn = event.target.closest("[data-tab]");
    if (tabBtn && tabBtn.dataset.tab !== tab) {
      tab = tabBtn.dataset.tab;
      shownKey = "";
      render();
      root.querySelector(`[data-tab="${tab}"]`)?.focus();
      return;
    }
    const menuBtn = event.target.closest("[data-cmd-menu]");
    if (menuBtn) {
      if (isAndroidTvDevice(device) || isSwitch2Device(device) || isWolDevice(device) || isWebOsDevice(device) || isRokuDevice(device) || isDenonDevice(device) || isSamsungDevice(device) || isSonyDevice(device) || isSonosDevice(device) || pluginIdentity(device) || isHubBtEntry(device.entry) || isHaDevice(device)) return;
      const c = device.commands[Number(menuBtn.dataset.cmdMenu)];
      if (c) openCommandMenu(menuBtn, c);
      return;
    }
    const cmd = event.target.closest("[data-cmd]");
    if (cmd) {
      const c = device.commands[Number(cmd.dataset.cmd)];
      if (c) sendAction({ deviceId: device.id, command: c.name, functionId: c.functionId }, c.name, cmd);
      return;
    }
    const act = event.target.closest("[data-act]")?.dataset.act;
    if (act === "more") openMoreKeys();
    else if (act === "learn") track(openLearnSheet({ device }), "[data-act='learn']");
    else if (act === "import") track(openImportSheet({ device }), "[data-act='import']");
    else if (act === "webos-edit") track(openWebOsSheet({ device }), "[data-act='webos-edit']");
    else if (act === "roku-edit") track(openRokuSheet({ device }), "[data-act='roku-edit']");
    else if (act === "samsung-edit") track(openSamsungSheet({ device }), "[data-act='samsung-edit']");
    else if (act === "sonos-edit") track(openSonosSheet({ device }), "[data-act='sonos-edit']");
    else if (act === "sony-edit") track(openSonySheet({ device }), "[data-act='sony-edit']");
    else if (act === "pair-again") {
      const opened = openPairingSheet({
        device,
        onDone: () => {
          const kind = pairingKindOf(device.entry);
          if (kind && root.querySelector("[data-pairing-status]")) showPairingStatus(device, kind);
        },
      });
      if (opened) track(opened, "[data-act='pair-again']");
    }
    else if (act === "webos-refresh") refreshWebOsDevice(device);
    else if (act === "sonos-refresh") refreshSonosDevice(device);
    else if (act === "roku-refresh") refreshRokuDevice(device);
    else if (act === "denon-refresh") refreshDenonDevice(device);
    else if (act === "samsung-refresh") refreshSamsungDevice(device);
    else if (act === "sony-refresh") refreshSonyDevice(device);
  });

  root.addEventListener("input", (event) => {
    if (event.target.id === "deviceSearch") {
      query = event.target.value;
      root.querySelector("#deviceRows").innerHTML = rowsMarkup();
    } else if (event.target.id === "commandSearch") {
      commandQuery = event.target.value;
      root.querySelector("#commandRows").innerHTML = commandRows();
    }
  });

  document.getElementById("appbar")?.addEventListener("click", (event) => {
    if (section.hidden || page !== "device" || !device) return;
    if (event.target.closest("[data-act='device-power']")) powerDevice();
    const menu = event.target.closest("[data-act='device-menu']");
    if (menu) openDeviceMenu(menu);
  });

  hub.subscribe(() => {
    if (!section.hidden) render();
  });

  function leavePage() {
    if (page === "settings") settings.hide();
    else if (page === "sweep") sweep.hide();
    else if (page === "lab") lab.hide();
  }

  return {
    onShow({ args = [] } = {}) {
      let next = args[0] ?? "";
      try {
        next = decodeURIComponent(next);
      } catch (_) {
        // A malformed escape is just an unknown device.
      }
      const nextPage = !next ? "list"
        : next === "lab" ? "lab"
        : args[1] === "settings" ? "settings"
        : args[1] === "sweep" ? "sweep"
        : "device";
      closeSheets();
      leavePage();
      stopAndroidTvStatus();
      if (next !== deviceId && nextPage !== "lab") {
        tab = "remote";
        commandQuery = "";
      }
      page = nextPage;
      if (page !== "list" && page !== "lab") deviceId = next;
      shownKey = "";
      pageShown = false;
      hub.ensureConfig();
      if (page === "settings") settings.show(deviceId);
      render();
    },
    onHide() {
      closeSheets();
      leavePage();
      stopAndroidTvStatus();
      shownKey = "";
      pageShown = false;
    },
    confirmLeave() {
      return page === "settings" ? settings.confirmLeave() : true;
    },
  };
}
