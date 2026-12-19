/* The advanced editor (#editor): docs/ADVANCED_EDITOR_REBUILD.md §8. The
   view draws from the model's draft and writes through model.apply(); it
   holds no graph data of its own. Save reports only in the status next to
   its button. The section carries data-dirty for the desktop app's hub
   switcher (desktop/src/preload.js). */

import * as api from "../api.js";
import * as hub from "../state.js";
import { ACTIVITY_TYPES, ROLE_TYPES, offerSwapRetarget, parseActivityActions, retargetActivitySlices, showSwapLeftovers } from "../wizard-model.js";
import { buttonPickerSheet, showCurrentRow } from "./button-picker.js";
import { inputNames } from "./device-settings-model.js";
import { confirmDialog, escapeHtml as esc, icon, imageTile, openMenu, openSheet, snackbar, spinner } from "../ui/shell.js";
import { ACTION_FIELDS, activityName, autoMapMissingSurfaces, composeFunctionMap, deviceLabel, isActivityMap, remotePrefix, text, typeOf } from "./advanced-editor-rules.js";
import { PANES, createJsonState } from "./advanced-editor-json.js";
import { KIND_GROUPS, NEW_ID, actionLabel, clearSurface, createModel, moveRole, nextOrder, pickerRows, rolePositions, samePick, setAction, surfaceName, waitMessage } from "./advanced-editor-model.js";
import { favoritesRole, tuningDefaultNotice } from "./favorites-model.js";

const TABS = [["setup", "Setup"], ["buttons", "Buttons"], ["groups", "Control groups"], ["json", "JSON (expert)"]];
const PRESSES = [["ButtonAction", "Press"], ["ButtonLongPressAction", "Hold"], ["ButtonDoublePressAction", "Double press"]];
const ICON_GLYPHS = ["tv", "movie", "sports_esports", "music_note", "speaker", "computer", "cast", "videocam", "settings_input_hdmi", "home", "settings_remote", "play_arrow", "bluetooth", "wifi", "schedule"];
const ICON_COLORS = ["#f26e21", "#1e88e5", "#43a047", "#8e24aa", "#e53935", "#455a64", "#000000", "none"];
// The remote fetches <BaseImageUri><ImageKey> and the hub answers it for any
// host; a new activity gets this one. Data for the remote, never fetched by
// the browser (.invalid can't resolve), so not written as a URL literal.
const ICON_BASE_URI = ["https:", "", "images.melodious.invalid", ""].join("/");

function ensureStylesheet() {
  // Production bakes advanced-editor.css into /assets/harmony-shell.css.
  if (globalThis.HARMONY_SIM !== true || document.querySelector("link[data-advanced-editor]")) return;
  const link = document.createElement("link");
  link.rel = "stylesheet";
  link.href = "css/advanced-editor.css";
  link.dataset.advancedEditor = "1";
  document.head.appendChild(link);
}

function iconColorHtml(color, selected) {
  const none = color === "none";
  const label = none ? "No background (transparent)" : `Colour ${color}`;
  return `<button type="button" class="ae-swatch" data-color="${color}" aria-pressed="${selected}" aria-label="${label}" style="--swatch:${none ? "transparent" : color}${none ? ";width:auto;padding:0 8px;border-radius:var(--shape-md)" : ""}">${none ? "None" : ""}</button>`;
}

const hubAdapter = {
  config: () => hub.state.config,
  refresh: () => hub.refreshConfig(),
  reload: () => hub.reloadConfig(),
};

export function createAdvancedEditorView(section) {
  const model = createModel({ hub: hubAdapter, api });
  const json = createJsonState(model, { onChange: () => { renderStatus(); renderIssues(); } });
  let tab = "setup";
  let surface = 0;
  let status = { kind: "idle" };
  let saving = false;
  let loading = false;
  let busyTimer = null;
  let unsubscribe = null;
  let pendingSwaps = [];
  const icon$ = { glyph: ICON_GLYPHS[0], color: ICON_COLORS[0], busy: false };

  section.innerHTML = `<div class="ae" data-ae>
    <div class="ae-head">
      <p class="ae-lead">Every field of an activity: devices, each remote's buttons, control groups and the raw data. Most changes are easier in <a href="#wizard">Activity setup</a>.</p>
      <div class="ae-now" data-now></div>
    </div>
    <div class="ae-layout">
      <nav class="ae-roster" aria-label="Activities" data-roster></nav>
      <div class="ae-work" data-work></div>
    </div>
  </div>`;
  const $ = (sel) => section.querySelector(sel);
  const work = $("[data-work]");

  const config = () => hub.state.config;
  const devices = () => hub.devices();
  const draft = () => model.draft;
  const mapsOfDraft = () => model.draft?.maps ?? [];

  function markDirty() {
    section.dataset.dirty = String(model.dirty());
  }

  function changed() {
    if (status.kind !== "saving") status = { kind: "idle" };
    markDirty();
    renderStatus();
    renderIssues();
  }

  function edit(fn, { redraw = false } = {}) {
    model.apply(fn);
    if (redraw) renderTab();
    renderRoster();
    changed();
  }

  /* -- roster and header ------------------------------------------------------ */

  function sortedActivities() {
    return [...(config()?.activityList?.Activities ?? [])]
      .sort((a, b) => (a.ActivityOrder ?? 0) - (b.ActivityOrder ?? 0));
  }

  function renderNow() {
    const id = hub.state.currentId;
    const running = id && id !== "-1" ? hub.activityById(id) : null;
    $("[data-now]").innerHTML = `<span class="ae-now-text">${id === "-1" ? "Everything is off" : running ? `Running: ${esc(activityName(running))}` : "Not read yet"}</span>
      <button type="button" class="btn btn-text btn-sm" data-act="poweroff">${icon("power_settings_new", { size: 18 })}Power everything off</button>`;
  }

  function renderRoster() {
    const rows = sortedActivities();
    const current = model.isNew ? NEW_ID : model.id;
    const items = rows.map((a, i) => {
      const id = text(a["Id-"]);
      const name = id === current ? activityName(draft().activity) : activityName(a);
      return `<li class="ae-roster-row${id === current ? " is-selected" : ""}">
        <button type="button" class="ae-roster-name" data-select="${esc(id)}" aria-current="${id === current}">${esc(name)}${id === hub.state.currentId ? ' <span class="ae-live">Running</span>' : ""}</button>
        <button type="button" class="icon-btn" data-move="${esc(id)}" data-dir="-1" aria-label="Move ${esc(name)} up"${i === 0 ? " disabled" : ""}>${icon("keyboard_arrow_up")}</button>
        <button type="button" class="icon-btn" data-move="${esc(id)}" data-dir="1" aria-label="Move ${esc(name)} down"${i === rows.length - 1 ? " disabled" : ""}>${icon("keyboard_arrow_down")}</button>
      </li>`;
    });
    if (model.isNew) items.push(`<li class="ae-roster-row is-selected"><span class="ae-roster-name">${esc(activityName(draft().activity))} <span class="ae-live">New</span></span></li>`);
    $("[data-roster]").innerHTML = `<p class="ae-roster-title">Order on the remote</p>
      <ul class="ae-roster-list">${items.join("") || '<li class="list-note">No activities yet. Make one in <a href="#wizard">Activity setup</a>.</li>'}</ul>
      <button type="button" class="btn btn-tonal btn-sm" data-act="sync">Refresh remote</button>`;
  }

  /* -- the editor ------------------------------------------------------------- */

  function renderWork() {
    if (!draft()) {
      work.innerHTML = `<div class="m-card ae-empty"><p>Choose an activity. New activities are made in <a href="#wizard">Activity setup</a>, or by duplicating one here.</p></div>`;
      renderStatus();
      return;
    }
    work.innerHTML = `<div class="ae-title"><h2 data-title>${esc(activityName(draft().activity))}</h2><span class="ae-meta">${model.isNew ? "New, not saved yet" : `Activity ${esc(model.id)}`}</span></div>
      <div class="seg-tabs ae-tabs" role="tablist">${TABS.map(([id, label]) => `<button type="button" role="tab" class="seg-tab" data-tab="${id}" aria-selected="${id === tab}">${label}</button>`).join("")}</div>
      <div class="ae-issues" data-issues></div>
      <div class="ae-panel" data-panel></div>
      <div class="ae-bar" data-bar>
        <div class="ae-status" role="status" aria-live="polite" data-status></div>
        <div class="ae-bar-actions">
          <button type="button" class="icon-btn" data-act="more" aria-haspopup="menu" aria-label="More">${icon("more_vert")}</button>
          <button type="button" class="btn btn-tonal" data-act="savesync">Save &amp; refresh remote</button>
          <button type="button" class="btn btn-filled" data-act="save" data-ae-save>Save</button>
        </div>
        <div class="ae-bar-extra" data-extra></div>
      </div>`;
    renderTab();
    renderIssues();
    renderStatus();
  }

  function renderTab() {
    const panel = $("[data-panel]");
    if (!panel || !draft()) return;
    section.querySelectorAll("[data-tab]").forEach((b) => b.setAttribute("aria-selected", String(b.dataset.tab === tab)));
    panel.innerHTML = tab === "setup" ? setupHtml() : tab === "buttons" ? buttonsHtml() : tab === "groups" ? groupsHtml() : jsonHtml();
    if (tab === "json") fitJson();
  }

  function field(label, control, hint = "") {
    // A select can't wrap: a long choice is also written out in full below it (#546).
    const chosen = control.startsWith("<select") ? control.match(/<option[^>]* selected>([^<]*)</)?.[1] ?? "" : "";
    const echo = chosen.length > 18 ? `<span class="ae-echo">${chosen}</span>` : "";
    return `<label class="ae-field"><span class="ae-label">${label}</span>${control}${echo}${hint ? `<span class="ae-hint">${hint}</span>` : ""}</label>`;
  }

  function setupHtml() {
    const a = draft().activity;
    const known = ACTIVITY_TYPES.find((t) => t.value === Number(a.Type));
    const group = KIND_GROUPS[Number(a.Type)];
    const kind = known && Number(a.ActivityGroup) === group ? String(a.Type) : "custom";
    const hasChannel = (a.Roles ?? []).some((r) => typeOf(r).includes("ChannelChanging"));
    const fav = favoritesRole(a);
    const tuningNotice = fav
      ? tuningDefaultNotice({ activities: config()?.activityList?.Activities, activityId: model.id, deviceId: fav.deviceId, deviceName: deviceLabel(config(), fav.deviceId), enabled: a.IsTuningDefault === true })
      : "";
    return `<div class="ae-grid">
      ${field("Name", `<input data-field="name" maxlength="96" value="${esc(text(a.Name))}" autocomplete="off">`, "Shown on the remote, in Home Assistant and over MQTT. Each activity needs its own.")}
      ${field("What it does", `<select data-field="kind">${kind === "custom" ? `<option value="custom" selected>Other (type ${esc(text(a.Type))}, group ${esc(text(a.ActivityGroup))})</option>` : ""}${ACTIVITY_TYPES.map((t) => `<option value="${t.value}"${String(t.value) === kind ? " selected" : ""}>${esc(t.label)}</option>`).join("")}</select>`)}
      ${hasChannel || a.DefaultChannel || a.DefaultStationName ? `${field("Default channel", `<input data-field="channel" inputmode="numeric" value="${esc(text(a.DefaultChannel))}" placeholder="None">`)}
      ${field("Default station name", `<input data-field="station" value="${esc(text(a.DefaultStationName ?? a.DefaultStation))}" placeholder="None">`)}` : ""}
      ${fav ? `<div class="ae-field"><label class="m-row ds-switch"><span class="m-row-text"><span class="ds-title">Show this device's favourites in this activity</span></span><input type="checkbox" role="switch" class="m-switch" data-field="tuningDefault"${a.IsTuningDefault === true ? " checked" : ""}></label>${tuningNotice ? `<p class="ae-hint" data-tuning-notice>${esc(tuningNotice)}</p>` : ""}</div>` : ""}
    </div>
    ${iconHtml()}
    <h3 class="m-section">Devices in this activity</h3>
    <p class="ae-hint">The hub turns devices on in the order shown, waiting after each, and off in their own order.</p>
    <ul class="ae-roles">${roleList(a.Roles, (r, i, place) => roleHtml(r, i, place)) || '<li class="list-note">No devices yet.</li>'}</ul>
    <button type="button" class="btn btn-tonal" data-act="addrole">${icon("add", { size: 18 })}Add a device</button>
    <h3 class="m-section">When it starts</h3>${stepsHtml(a.EnterActions, "EnterActions")}
    <h3 class="m-section">When it ends</h3>${stepsHtml(a.LeaveActions, "LeaveActions")}`;
  }

  function iconHtml() {
    const a = draft().activity;
    const name = text(a.ImageKey).match(/^Activity\/([A-Za-z0-9_-]{1,96})\.png$/)?.[1] ?? "";
    return `<div class="ae-icon"><span class="ae-label">Icon on the remote</span>
      <div class="ae-icon-row">
        <span class="ae-icon-preview">${name ? imageTile(`/api/remote-images/image?name=${encodeURIComponent(name)}`, "tv", { size: 56 }) : "No icon"}</span>
        <div class="ae-icon-tools">
          <div class="ae-swatches" role="group" aria-label="Symbol">${ICON_GLYPHS.map((g) => `<button type="button" class="icon-btn" data-glyph="${g}" aria-pressed="${g === icon$.glyph}" aria-label="${g.replace(/_/g, " ")}">${icon(g, { size: 20 })}</button>`).join("")}</div>
          <div class="ae-swatches" role="group" aria-label="Tile colour">${ICON_COLORS.map((c) => iconColorHtml(c, c === icon$.color)).join("")}</div>
          <div class="ae-row-actions">
            <button type="button" class="btn btn-tonal btn-sm" data-act="iconuse"${icon$.busy ? " disabled" : ""}>Use this symbol</button>
            <label class="btn btn-tonal btn-sm ae-upload">Upload image…<input type="file" accept="image/*" data-upload hidden${icon$.busy ? " disabled" : ""}></label>
            ${name ? `<button type="button" class="btn btn-text btn-sm" data-act="iconremove">Remove icon</button>` : ""}
          </div>
          <p class="ae-hint">An icon is stored on the hub straight away; the activity uses it from its next save.</p>
        </div>
      </div></div>`;
  }

  /** Each role's row with its place in the two orders (1 for the first):
      what the row shows, whatever numbers the config holds (#560). */
  function roleList(roles, row) {
    const on = rolePositions(roles, "PowerOnOrder");
    const off = rolePositions(roles, "PowerOffOrder");
    return (roles ?? []).map((r, i) => row(r, i, { PowerOnOrder: on[i], PowerOffOrder: off[i] })).join("");
  }

  function roleHtml(role, i, place) {
    const dev = text(role["DeviceId-"]);
    const entry = hub.deviceById(dev)?.entry;
    const inputs = entry ? inputNames(entry) : [];
    const input = text(role.SelectedInput?.Name);
    const type = text(role.__type);
    const known = ROLE_TYPES.some((r) => r.type === type);
    const options = (list, current, extra) => `${extra}${list.map(([v, l]) => `<option value="${esc(v)}"${v === current ? " selected" : ""}>${esc(l)}</option>`).join("")}`;
    const delay = role.NextDevicePowerOnDelay == null ? "" : text(role.NextDevicePowerOnDelay);
    return `<li class="m-card ae-role" data-role="${i}">
      <div class="ae-grid">
        ${field("Device", `<select data-role-field="device">${options(devices().map((d) => [d.id, d.name]), dev, hub.deviceById(dev) ? "" : `<option value="${esc(dev)}" selected>Unavailable device ${esc(dev)}</option>`)}</select>`)}
        ${field("Its job", `<select data-role-field="type">${options(ROLE_TYPES.map((r) => [r.type, r.label]), type, known ? "" : `<option selected>${esc(type)}</option>`)}</select>`)}
        ${field("Input to switch to", `<select data-role-field="input">${options(inputs.map((n) => [n, n]), input, `<option value="">No input change</option>${input && !inputs.includes(input) ? `<option value="${esc(input)}" selected>${esc(input)} (not listed by the device)</option>` : ""}`)}</select>`)}
        ${field("Wait after turning on (ms)", `<span class="ae-stepper"><button type="button" class="icon-btn" data-delay="-500" aria-label="Wait less">−</button><input data-role-field="delay" inputmode="numeric" value="${esc(delay)}" placeholder="Default"><button type="button" class="icon-btn" data-delay="500" aria-label="Wait more">+</button></span>`)}
      </div>
      <div class="ae-role-order">
        <span>Turns on step ${place.PowerOnOrder} <button type="button" class="icon-btn" data-order="PowerOnOrder" data-dir="-1" aria-label="Turn on earlier">${icon("keyboard_arrow_up")}</button><button type="button" class="icon-btn" data-order="PowerOnOrder" data-dir="1" aria-label="Turn on later">${icon("keyboard_arrow_down")}</button></span>
        <span>Turns off step ${place.PowerOffOrder} <button type="button" class="icon-btn" data-order="PowerOffOrder" data-dir="-1" aria-label="Turn off earlier">${icon("keyboard_arrow_up")}</button><button type="button" class="icon-btn" data-order="PowerOffOrder" data-dir="1" aria-label="Turn off later">${icon("keyboard_arrow_down")}</button></span>
        <button type="button" class="btn btn-text is-destructive btn-sm" data-act="removerole">Remove</button>
      </div>
    </li>`;
  }

  function stepsHtml(actions, key) {
    const steps = parseActivityActions(actions);
    const list = steps === null
      ? `<li>Custom steps kept as they are.</li>`
      : steps.map((s) => `<li>${s.kind === "delay" ? `Wait ${esc(text(Number.isInteger(s.seconds) ? s.seconds : s.seconds.toFixed(1)))} s` : `${esc(deviceLabel(config(), s.deviceId))}: ${esc(s.command)}${s.holdMs ? ` (held ${s.holdMs} ms)` : ""}`}</li>`).join("") || "<li>Nothing.</li>";
    return `<ol class="ae-steps">${list}</ol><div class="ae-row-actions">${model.isNew ? "" : `<a class="btn btn-text btn-sm" href="#wizard/${encodeURIComponent(model.id)}">Edit in Activity setup</a>`}<button type="button" class="btn btn-text btn-sm" data-act="jsonof" data-key="${key}">Edit as JSON</button></div>`;
  }

  /* -- Buttons ----------------------------------------------------------------- */

  function surfaces() {
    return mapsOfDraft().map((m, i) => ({ m, i })).filter(({ m }) => isActivityMap(m));
  }

  function buttonsHtml() {
    const list = surfaces();
    if (!list.length) return `<p class="list-note">This activity has no remote maps. Activity setup makes them.</p>`;
    if (!list.some((s) => s.i === surface)) surface = list[0].i;
    const map = mapsOfDraft()[surface];
    const rows = (map.Buttons ?? []).map((b, bi) => `<li class="ae-key" data-button="${bi}">
        <span class="ae-key-name">${esc(text(b?.ButtonKey || b?.TextOnRemote) || `Button ${bi + 1}`)}</span>
        ${PRESSES.map(([f, l]) => `<button type="button" class="ae-press" data-press="${f}"><span class="ae-label">${l}</span><span class="ae-press-value">${esc(actionLabel(b?.[f], map, config()))}</span></button>`).join("")}
      </li>`).join("");
    return `<div class="ae-chips" role="group" aria-label="Remote">${list.map(({ m, i }) => `<button type="button" class="chip" data-surface="${i}" aria-pressed="${i === surface}">${esc(surfaceName(m))}<small>${esc(text(m.ButtonMapIdentifier))}</small></button>`).join("")}</div>
      <p class="ae-hint">${(map.Buttons ?? []).length} buttons. Tap a value to choose a command or a sequence.</p>
      <ul class="ae-keys">${rows || '<li class="list-note">No buttons on this map.</li>'}</ul>
      <button type="button" class="btn btn-text is-destructive" data-act="clearsurface">Clear this remote's buttons</button>`;
  }

  function openPicker(bi, field) {
    const map = mapsOfDraft()[surface];
    const button = map?.Buttons?.[bi];
    if (!button) return;
    const before = structuredClone(model.draft);
    const beforeVersion = model.version;
    let done = false;
    const chips = [...devices().map((d) => ({ id: d.id, label: d.name })), { id: "seq", label: "Sequences" }];
    const fieldNow = (tab) => mapsOfDraft()[surface].Buttons[bi][tab];
    // A sequence from another map is copied in: look it up in the live draft.
    const pick = (tab, action, from) => model.apply((d, alloc) => setAction(d, surface, bi, tab, action, alloc, from && d.maps.find((m) => m.ButtonMapIdentifier === from.ButtonMapIdentifier)));
    const softPad = typeOf(button).includes("SoftRemoteButton") && Number(button.FunctionGroupType) === 2;
    openSheet({
      ...buttonPickerSheet({
        label: text(button.ButtonKey || button.TextOnRemote) || "Button",
        tabs: PRESSES.map(([id, label]) => ({ id, label })),
        startTab: field,
        tabsLabel: "When the button is",
        chips,
        now: (tab) => `Now: ${actionLabel(fieldNow(tab), mapsOfDraft()[surface], config())}${softPad && tab === "ButtonLongPressAction" ? " · 123 number pad digits send taps only (hold breaks taps); use an on-screen button for holds." : ""}`,
        tabEnabled: () => true,
        canClear: () => ACTION_FIELDS.some((f) => mapsOfDraft()[surface].Buttons[bi][f]),
        canUndo: () => model.version !== beforeVersion,
        startChip: (tab) => {
          const a = fieldNow(tab);
          if (typeOf(a).includes("Sequence")) return "seq";
          const dev = text(a?.["DeviceId-"]);
          return chips.some((c) => c.id === dev) ? dev : chips[0].id;
        },
        rows: (tab, chip) => pickerRows(model.draft, surface, chip, devices()).map((row) => ({
          label: row.label,
          current: samePick(fieldNow(tab), row.pick),
          pick: () => pick(tab, row.pick, row.from),
        })),
        extraRows: (tab) => [{ label: "Nothing", current: !fieldNow(tab), pick: () => pick(tab, null) }],
        onClear: () => { for (const [f] of PRESSES) pick(f, null); },
        onUndo: () => { model.apply((d) => Object.assign(d, structuredClone(before))); },
        onDone: () => { done = true; },
      }),
      onClose: () => {
        if (!done) model.apply((d) => Object.assign(d, structuredClone(before)));
        renderTab();
        changed();
        section.querySelector(`[data-button="${bi}"] [data-press="${field}"]`)?.focus();
      },
    });
    const sheet = document.querySelector("dialog.pick-sheet:last-of-type .sheet-content");
    if (sheet) showCurrentRow(sheet);
  }

  /* -- Control groups ---------------------------------------------------------- */

  function groupsHtml() {
    const fn = draft().fn;
    const groups = fn?.FunctionGroups ?? [];
    return `<p class="ae-hint">Control groups tell a screen remote which device each kind of control goes to.</p>
      <ul class="ae-groups">${groups.map((g) => {
        const devs = [...new Set((g.Functions ?? []).map((f) => deviceLabel(config(), f?.["DeviceId-"])))];
        return `<li class="m-row"><span class="m-row-text"><span class="m-row-title">${esc(text(g.Name) || "Unnamed")}</span><span class="m-row-sub">${esc(devs.join(", ") || "No device")}</span></span></li>`;
      }).join("") || `<li class="list-note">${fn ? "No control groups." : "This activity has no control-group map yet."}</li>`}</ul>
      <div class="ae-row-actions"><button type="button" class="btn btn-tonal" data-act="rebuildgroups">Rebuild from the devices</button><button type="button" class="btn btn-text" data-act="jsonof" data-key="fn">Edit as JSON</button></div>`;
  }

  /* -- JSON -------------------------------------------------------------------- */

  function jsonHtml() {
    const texts = json.load();
    return `<p class="ae-hint">For fields no other control covers. Valid JSON goes into this activity as you type; while a pane isn't valid, Save waits.</p>
      ${PANES.map((p) => `<div class="ae-json" data-pane="${p.id}">
        <div class="ae-json-head"><span class="ae-label">${p.label}</span>
          <span class="ae-row-actions"><button type="button" class="btn btn-text btn-sm" data-json="format">Format</button><button type="button" class="btn btn-text btn-sm" data-json="copy">Copy</button>${model.isNew ? "" : `<button type="button" class="btn btn-text btn-sm" data-json="reset">Use the hub's copy</button>`}</span></div>
        <textarea spellcheck="false" data-json-text="${p.id}" aria-label="${p.label} as JSON">${esc(texts[p.id])}</textarea>
        <p class="ae-error" data-json-error="${p.id}">${esc(json.state.errors[p.id] ?? "")}</p>
      </div>`).join("")}
      <div class="ae-row-actions"><a class="btn btn-text btn-sm" href="/export/activities">Download ActivityList</a><a class="btn btn-text btn-sm" href="/export/maps">Download MapList</a><a class="btn btn-text btn-sm" href="/export/functions">Download FunctionList</a></div>`;
  }

  function fitJson() {
    section.querySelectorAll("[data-json-text]").forEach((t) => {
      t.rows = Math.min(40, Math.max(6, t.value.split("\n").length + 1));
    });
  }

  function refreshJsonPanes(keep) {
    if (tab !== "json") return;
    const texts = json.load({ keep });
    section.querySelectorAll("[data-json-text]").forEach((t) => {
      if (t.dataset.jsonText !== keep && document.activeElement !== t) t.value = texts[t.dataset.jsonText];
      const err = section.querySelector(`[data-json-error="${t.dataset.jsonText}"]`);
      if (err) err.textContent = json.state.errors[t.dataset.jsonText] ?? "";
    });
  }

  /* -- issues and status ----------------------------------------------------------- */

  function renderIssues() {
    const box = $("[data-issues]");
    if (!box || !draft()) return;
    const issues = model.issues().filter((i) => !i.other || i.blocks);
    // One line per kind of problem: an imported setup can have hundreds of one kind.
    const groups = new Map();
    for (const i of issues) {
      const g = groups.get(i.rule) ?? { first: i, count: 0, other: 0 };
      g.count += 1;
      if (i.other) g.other += 1;
      groups.set(i.rule, g);
    }
    const lines = [...groups.values()].sort((a, b) => Number(b.first.blocks) - Number(a.first.blocks));
    box.innerHTML = lines.map(({ first: i, count, other }) => `<p class="ae-issue${i.blocks ? " is-error" : ""}">${icon("info_outlined", { size: 18 })}<span>${esc(i.message)}${count > 1 ? ` <b>And ${count - 1} more like it${other ? `, ${other} in other activities` : ""}.</b>` : ""}</span>${i.blocks && i.tab !== tab ? ` <button type="button" class="btn btn-text btn-sm" data-tab="${i.tab}">Show</button>` : ""}</p>`).join("");
  }

  function renderStatus() {
    markDirty();
    const box = $("[data-status]");
    const extra = $("[data-extra]");
    if (!box) return;
    const dirty = model.dirty();
    const s = status;
    let line;
    let actions = "";
    if (s.kind === "saving") line = `${spinner()}Saving… this can take 20 seconds. ${s.elapsed ?? 0} s`;
    else if (s.kind === "saved") line = `${s.message && (s.unknown || s.unchanged) ? esc(s.message) : `Saved at ${esc(s.at)}.`}`;
    else if (s.kind === "blocked") {
      line = `Can't save yet: ${esc(s.reason)}`;
      if (s.plans?.length) actions = `<button type="button" class="btn btn-filled btn-sm" data-act="fixsave">Fix and save…</button>`;
      if (s.issues?.[0]?.rule === "name") actions += `<button type="button" class="btn btn-text btn-sm" data-act="rename">Rename</button>`;
    } else if (s.kind === "conflict") {
      line = "Another change to this activity reached the hub first.";
      actions = `<button type="button" class="btn btn-text btn-sm" data-act="diff">Show differences</button><button type="button" class="btn btn-text btn-sm" data-act="keepmine">Keep mine</button><button type="button" class="btn btn-text btn-sm" data-act="usehub">Use the hub's</button>`;
    } else if (s.kind === "busy" || s.kind === "unknown" || s.kind === "error") line = esc(s.message);
    else line = dirty ? "Unsaved changes." : "Saved. Matches the hub.";
    box.className = `ae-status is-${s.kind}${dirty && s.kind === "idle" ? " is-dirty" : ""}`;
    box.innerHTML = line;
    if (extra) extra.innerHTML = actions;
    section.querySelectorAll("[data-act=save], [data-act=savesync]").forEach((b) => { b.disabled = saving; });
  }

  function setStatus(next) {
    status = next;
    renderStatus();
    $("[data-bar]")?.scrollIntoView?.({ block: "nearest" });
  }

  /* -- saving ------------------------------------------------------------------ */

  async function save({ syncRemote = false, fixes = [] } = {}) {
    if (saving) return;
    json.flush(); // review B5: never post past text typed a moment ago
    if (tab === "json") refreshJsonPanes();
    saving = true;
    const started = Date.now();
    setStatus({ kind: "saving", elapsed: 0 });
    const tick = setInterval(() => { if (status.kind === "saving") { status.elapsed = Math.round((Date.now() - started) / 1000); renderStatus(); } }, 1000);
    let result;
    try {
      result = await model.save({ syncRemote, fixes });
    } catch (error) {
      result = { kind: "error", message: `Not saved: ${error?.message || "unexpected error"}. Your changes are still here.` };
    } finally {
      clearInterval(tick);
      saving = false;
    }
    const reports = result.kind === "saved" ? pendingSwaps.splice(0) : [];
    if (result.kind === "saved") {
      result.at = new Date().toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
      json.load({ force: true });
      renderRoster();
      renderWork();
      snackbar(result.unknown || result.unchanged ? result.message : "Saved.");
    } else if (result.kind === "busy") {
      clearTimeout(busyTimer);
      let left = result.retryAfter;
      busyTimer = setInterval(() => {
        left -= 1;
        if (status.kind !== "busy" || left <= 0) { clearInterval(busyTimer); if (status.kind === "busy") setStatus({ kind: "idle" }); return; }
        status.message = waitMessage(left, status.starting);
        renderStatus();
      }, 1000);
    }
    setStatus(result);
    renderIssues();
    if (reports.length) await showSwapLeftovers(confirmDialog, activityName(draft()?.activity), reports, draft());
    return result;
  }

  async function fixAndSave() {
    const plans = status.plans ?? [];
    const syncRemote = Boolean(status.syncRemote);
    const ok = await new Promise((resolve) => {
      let answer = false;
      openSheet({
        label: "Fix and save",
        render: (content, close) => {
          content.innerHTML = `<h2 class="sheet-title">Fix and save</h2>
            <p>Save makes these changes${plans.some((p) => p.other) ? ", some of them in other activities" : ""}:</p>
            ${plans.map((p) => `<h3 class="m-section">${esc(p.label)}${p.other ? " (other activities too)" : ""}</h3><ul class="ae-changes">${p.changes.map((c) => `<li>${esc(c)}</li>`).join("")}</ul>`).join("")}
            <div class="m-dialog-actions"><button type="button" class="btn btn-text" data-answer="">Cancel</button><button type="button" class="btn btn-filled" data-answer="yes">Make these changes and save</button></div>`;
          content.addEventListener("click", (e) => {
            const b = e.target.closest("[data-answer]");
            if (!b) return;
            answer = Boolean(b.dataset.answer);
            close();
          });
        },
        onClose: () => resolve(answer),
      });
    });
    if (ok) await save({ syncRemote, fixes: plans.map((p) => p.id) });
  }

  /* -- selection and leaving ---------------------------------------------------- */

  async function askDiscard() {
    json.flush();
    if (!model.dirty()) return true;
    const discard = await confirmDialog({
      title: "Discard your changes?",
      text: `“${activityName(draft().activity)}” has changes that aren't saved.`,
      confirmLabel: "Discard",
      destructive: true,
    });
    if (discard) {
      model.discard();
      pendingSwaps = [];
      markDirty();
    }
    return discard;
  }

  function autoMapDraft() {
    const { created, donor } = autoMapMissingSurfaces(config(), model.id, model.alloc);
    if (!created.length) return;
    model.apply((d) => { d.maps.push(...created); });
    const names = [...new Set(created.map(surfaceName))];
    const remotes = names.length <= 2 ? names.join(" and ") : `${names.slice(0, -1).join(", ")} and ${names.at(-1)}`;
    const act = activityName(draft().activity);
    const from = surfaceName(donor);
    snackbar(created.length === 1
      ? `Added a ${remotes} button map to ${act}, copied from your ${from} map. Review it in On-screen buttons.`
      : `Added ${remotes} button maps to ${act}, copied from your ${from} map. Review them in On-screen buttons.`);
  }

  function openActivity(id) {
    if (!model.open(id)) return false;
    pendingSwaps = [];
    autoMapDraft();
    return true;
  }

  async function select(id) {
    if (text(id) === model.id && !model.isNew) return;
    if (!(await askDiscard())) return;
    openActivity(id);
    status = { kind: "idle" };
    surface = 0;
    json.load({ force: true });
    renderRoster();
    renderWork();
  }

  /* -- events ------------------------------------------------------------------- */

  section.addEventListener("input", (e) => {
    const t = e.target;
    if (t.dataset.jsonText) {
      json.input(t.dataset.jsonText, t.value);
      section.dataset.dirty = "true";
      return;
    }
    const f = t.dataset.field;
    if (f === "name") {
      edit((d) => { d.activity.Name = t.value; d.activity.ActivityDisplayName = t.value; });
      const title = $("[data-title]");
      if (title) title.textContent = t.value || "Unnamed activity";
    } else if (f === "channel") edit((d) => { d.activity.DefaultChannel = t.value || null; });
    else if (f === "station") edit((d) => { d.activity.DefaultStationName = t.value || null; if ("DefaultStation" in d.activity) d.activity.DefaultStation = t.value || null; });
    else if (t.dataset.roleField === "delay") {
      const i = Number(t.closest("[data-role]").dataset.role);
      const v = t.value.trim();
      if (v === "" || /^\d+$/.test(v)) edit((d) => { d.activity.Roles[i].NextDevicePowerOnDelay = v === "" ? null : Number(v); });
    }
  });

  section.addEventListener("change", async (e) => {
    const t = e.target;
    if (t.dataset.field === "kind" && t.value !== "custom") {
      edit((d) => { d.activity.Type = Number(t.value); d.activity.ActivityGroup = KIND_GROUPS[Number(t.value)]; });
    } else if (t.dataset.field === "tuningDefault") {
      edit((d) => { d.activity.IsTuningDefault = Boolean(t.checked); }, { redraw: true });
    }
    const rf = t.dataset.roleField;
    if (rf && rf !== "delay") {
      const i = Number(t.closest("[data-role]").dataset.role);
      const oldId = rf === "device" ? text(draft()?.activity.Roles[i]?.["DeviceId-"]) : "";
      const newId = rf === "device" ? text(t.value) : "";
      edit((d) => {
        const role = d.activity.Roles[i];
        if (rf === "device") { role["DeviceId-"] = Number(t.value); role.SelectedInput = null; }
        if (rf === "type") role.__type = t.value;
        if (rf === "input") role.SelectedInput = t.value ? { ChannelNumber: null, "Id-": role.SelectedInput?.["Id-"] ?? 0, Name: t.value } : null;
      }, { redraw: rf === "device" });
      if (rf === "device" && oldId && newId && oldId !== newId) {
        const to = hub.deviceById(newId), from = deviceLabel(config(), oldId);
        if (to && await offerSwapRetarget(openSheet, esc, draft(), oldId, from, to.name)) {
          let unmatched = [];
          edit((d) => { unmatched = retargetActivitySlices({ maps: d.maps, fn: d.fn, fromId: oldId, toDevice: to }).unmatched; }, { redraw: true });
          if (unmatched.length) pendingSwaps.push({ fromId: oldId, fromName: from, toName: to.name, unmatched });
        }
      }
    }
    if (t.matches("[data-upload]") && t.files?.[0]) {
      try {
        const image = await loadImage(t.files[0]);
        await storeIcon(png(image, 70), png(image, 38));
      } catch (error) {
        snackbar(error.message, { error: true });
      }
    }
  });

  section.addEventListener("focusout", (e) => {
    const t = e.target;
    if (t.dataset?.jsonText) {
      json.flush();
      refreshJsonPanes();
    }
    if (t.dataset?.roleField === "delay") t.value = text(draft()?.activity.Roles[Number(t.closest("[data-role]").dataset.role)]?.NextDevicePowerOnDelay ?? "");
  });

  section.addEventListener("click", async (e) => {
    const t = e.target.closest("button, a");
    if (!t) return;
    const d = t.dataset;
    if (d.select) return select(d.select);
    if (d.move) {
      const r = await model.move(d.move, Number(d.dir));
      if (r.kind !== "saved") setStatus(r);
      return renderRoster();
    }
    if (d.tab) {
      json.flush();
      tab = d.tab;
      renderTab();
      return renderIssues();
    }
    if (d.surface) { surface = Number(d.surface); return renderTab(); }
    if (d.press) return openPicker(Number(t.closest("[data-button]").dataset.button), d.press);
    if (d.order) {
      const i = Number(t.closest("[data-role]").dataset.role);
      return edit((dr) => moveRole(dr.activity.Roles, i, d.order, Number(d.dir)), { redraw: true });
    }
    if (d.delay) {
      const i = Number(t.closest("[data-role]").dataset.role);
      return edit((dr) => { const r = dr.activity.Roles[i]; r.NextDevicePowerOnDelay = Math.max(0, Number(r.NextDevicePowerOnDelay ?? 0) + Number(d.delay)); }, { redraw: true });
    }
    if (d.glyph || d.color) {
      if (d.glyph) icon$.glyph = d.glyph;
      if (d.color) icon$.color = d.color;
      section.querySelectorAll("[data-glyph]").forEach((b) => b.setAttribute("aria-pressed", String(b.dataset.glyph === icon$.glyph)));
      section.querySelectorAll("[data-color]").forEach((b) => b.setAttribute("aria-pressed", String(b.dataset.color === icon$.color)));
      return;
    }
    if (d.json) {
      const pane = t.closest("[data-pane]").dataset.pane;
      const area = section.querySelector(`[data-json-text="${pane}"]`);
      if (d.json === "format") { area.value = json.format(pane); json.input(pane, area.value); }
      if (d.json === "copy") { await navigator.clipboard?.writeText(area.value).catch(() => {}); snackbar("Copied."); }
      if (d.json === "reset") { json.reset(pane); area.value = json.state.texts[pane]; refreshJsonPanes(); changed(); }
      return;
    }
    switch (d.act) {
      case "save": return save();
      case "savesync": return model.dirty() ? save({ syncRemote: true }) : syncRemote();
      case "fixsave": return fixAndSave();
      case "rename": tab = "setup"; renderTab(); return $("[data-field=name]")?.select();
      case "poweroff": await hub.setRunning("-1"); return renderNow();
      case "sync": return syncRemote();
      case "addrole": return addRole();
      case "removerole": {
        const i = Number(t.closest("[data-role]").dataset.role);
        return edit((dr) => { dr.activity.Roles.splice(i, 1); }, { redraw: true });
      }
      case "clearsurface": {
        const map = mapsOfDraft()[surface];
        const n = (map?.Buttons ?? []).filter((b) => ACTION_FIELDS.some((f) => b?.[f])).length;
        if (await confirmDialog({ title: "Clear this remote's buttons?", text: `${n} buttons on ${surfaceName(map)} will do nothing until you set them again. The activity's other remotes keep theirs.`, confirmLabel: "Clear", destructive: true })) {
          edit((dr) => clearSurface(dr, surface), { redraw: true });
        }
        return;
      }
      case "rebuildgroups": return edit((dr) => { dr.fn = composeFunctionMap(model.preview(), dr.activity); }, { redraw: true });
      case "jsonof": json.flush(); tab = "json"; renderTab(); return section.querySelector(`[data-json-text="${d.key === "fn" ? "fn" : "activity"}"]`)?.focus();
      case "iconuse": return storeIcon(glyphPng(70), glyphPng(38));
      case "iconremove": return edit((dr) => { dr.activity.ImageKey = null; dr.activity.BaseImageUri = null; }, { redraw: true });
      case "more": return moreMenu(t);
      case "diff": return showDiff();
      case "keepmine": model.keepMine(); return setStatus({ kind: "idle" });
      case "usehub": if (model.useHub()) { pendingSwaps = []; autoMapDraft(); } json.load({ force: true }); status = { kind: "idle" }; renderRoster(); return renderWork();
      default:
    }
  });

  function addRole() {
    const first = devices()[0];
    if (!first) return snackbar("Add a device on the Devices tab first.", { error: true });
    edit((d, alloc) => {
      const roles = d.activity.Roles ?? (d.activity.Roles = []);
      roles.push({ SelectedInput: null, __type: "PlayMediaActivityRole", PowerOnOrder: nextOrder(roles, "PowerOnOrder"), "DeviceId-": Number(first.id), NextDevicePowerOnDelay: null, "Id-": alloc.id(), PowerOffOrder: nextOrder(roles, "PowerOffOrder") });
    }, { redraw: true });
  }

  async function syncRemote() {
    try {
      await api.syncActivities();
      snackbar("The remotes will load this setup again.");
    } catch (error) {
      snackbar(`Couldn't refresh the remote: ${error.message}`, { error: true });
    }
  }

  function showDiff() {
    openSheet({
      label: "What changed on the hub",
      render: (content, close) => {
        content.innerHTML = `<h2 class="sheet-title">What changed on the hub</h2><ul class="ae-changes">${(status.changes ?? []).map((c) => `<li>${esc(c)}</li>`).join("")}</ul>
          <p class="ae-hint">Keep mine saves your version over these; Use the hub's drops your changes.</p><div class="m-dialog-actions"><button type="button" class="btn btn-text" data-close>Close</button></div>`;
        content.querySelector("[data-close]").addEventListener("click", close);
      },
    });
  }

  function moreMenu(anchor) {
    const id = model.id;
    const running = !model.isNew && id === hub.state.currentId;
    openMenu({
      anchor,
      label: "More",
      items: [
        { id: "run", label: "Start this activity", icon: "play_arrow", disabled: model.isNew },
        { id: "dup", label: "Duplicate", icon: "content_paste_outlined", disabled: model.isNew },
        { id: "del", label: running ? "Delete (stop it first)" : "Delete", icon: "delete_outlined", destructive: true, disabled: model.isNew || running },
      ],
      onSelect: async (choice) => {
        if (choice === "run") { await hub.setRunning(id); renderNow(); renderRoster(); }
        if (choice === "dup") {
          if (!(await askDiscard())) return;
          model.open(id);
          model.duplicate();
          json.load({ force: true });
          status = { kind: "idle" };
          renderRoster();
          renderWork();
        }
        if (choice === "del") {
          const others = model.deletePlan(id);
          const ok = await confirmDialog({
            title: `Delete “${activityName(draft().activity)}”?`,
            text: `Its remote maps and control groups go too.${others.length ? ` In other places: ${others.join("; ")}.` : ""}`,
            confirmLabel: "Delete",
            destructive: true,
          });
          if (!ok) return;
          setStatus({ kind: "saving", elapsed: 0 });
          const r = await model.deleteActivity(id);
          if (r.kind === "saved") {
            snackbar("Deleted.");
            status = { kind: "idle" };
            renderRoster();
            renderWork();
          } else setStatus(r);
        }
      },
    });
  }

  /* -- icon ---------------------------------------------------------------------- */

  function tile(size, draw) {
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = size;
    const g = canvas.getContext("2d");
    const r = size * 0.22;
    if (icon$.color !== "none") {
      g.beginPath();
      g.roundRect(0, 0, size, size, r);
      g.fillStyle = icon$.color;
      g.fill();
    }
    draw(g);
    return canvas.toDataURL("image/png");
  }

  function glyphPng(size) {
    return tile(size, (g) => {
      const d = [...icon(icon$.glyph).matchAll(/ d="([^"]*)"/g)].map((m) => m[1]).join(" ");
      const scale = (size * 0.62) / 24;
      g.translate((size - 24 * scale) / 2, (size - 24 * scale) / 2);
      g.scale(scale, scale);
      g.fillStyle = "#ffffff";
      g.fill(new Path2D(d));
    });
  }

  function png(image, size) {
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = size;
    const w = image.naturalWidth || image.width;
    const h = image.naturalHeight || image.height;
    const side = Math.min(w, h);
    canvas.getContext("2d").drawImage(image, (w - side) / 2, (h - side) / 2, side, side, 0, 0, size, size);
    return canvas.toDataURL("image/png");
  }

  // A data: URL, not blob: — the desktop app's CSP allows only data: images.
  function loadImage(file) {
    return new Promise((resolve, reject) => {
      const bad = () => reject(new Error("That file isn't an image this browser can open."));
      const reader = new FileReader();
      reader.onerror = bad;
      reader.onload = () => {
        const image = new Image();
        image.onload = () => resolve(image);
        image.onerror = bad;
        image.src = String(reader.result || "");
      };
      reader.readAsDataURL(file);
    });
  }

  async function storeIcon(image, thumbnail) {
    icon$.busy = true;
    renderTab();
    try {
      const result = await api.saveActivityIcon({ image, thumbnail });
      if (typeof result.imageKey !== "string") throw new Error("The hub didn't return the icon's name.");
      edit((d) => { d.activity.ImageKey = result.imageKey; if (!d.activity.BaseImageUri) d.activity.BaseImageUri = ICON_BASE_URI; });
      document.dispatchEvent(new CustomEvent("melodious:images-changed"));
      snackbar("Icon stored on the hub. Save the activity to use it.");
    } catch (error) {
      snackbar(`The icon wasn't stored: ${error.status === 404 ? "update the hub to set icons" : error.message}`, { error: true });
    } finally {
      icon$.busy = false;
      renderTab();
    }
  }

  /* -- view lifecycle ------------------------------------------------------------- */

  function onHub() {
    if (section.hidden || loading) return;
    renderNow();
    if (!saving) renderRoster();
    if (!model.draft && model.ready() && !saving) openFirst();
    else if (tab === "json") refreshJsonPanes(document.activeElement?.dataset?.jsonText);
  }

  function openFirst() {
    const first = sortedActivities()[0];
    if (first && openActivity(first["Id-"])) {
      json.load({ force: true });
      renderWork();
    }
  }

  return {
    async onShow({ args = [] } = {}) {
      let activityId = "";
      try { activityId = decodeURIComponent(args[0] ?? ""); } catch (_) {}
      ensureStylesheet();
      unsubscribe ??= hub.subscribe(onHub);
      if (!model.draft) work.innerHTML = `<div class="m-center">${spinner("Loading")}</div>`;
      loading = true;
      try { await hub.ensureFreshConfig(); } finally { loading = false; }
      if (section.hidden) return;
      if (hub.state.configError) {
        work.innerHTML = `<div class="notice notice-error" role="alert">Couldn't read the hub: ${esc(hub.state.configError.message)}</div>`;
        return;
      }
      renderNow();
      if (model.draft && !model.isNew && !hub.activityById(model.id)) model.close();
      if (activityId && hub.activityById(activityId)) await select(activityId);
      else if (!model.draft) openFirst();
      renderRoster();
      renderWork();
    },
    onHide() {
      json.flush();
      clearInterval(busyTimer);
    },
    async confirmLeave() {
      if (saving) {
        snackbar("Saving to the hub… one moment");
        return false;
      }
      return askDiscard();
    },
  };
}
