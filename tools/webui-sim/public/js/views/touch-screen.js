/* Touch & Home Assistant Control Studio (#touch/<activityId>[/<remote>]):
   On-screen buttons, physical hard keys (16417 mirror) and swipe/tap gestures
   for one activity. With the EquadID of a remote without a screen (16414,
   16422, 16423) it edits that remote's hard keys for the activity instead;
   a remote in the address means the page was opened from Settings →
   Remotes, which its back arrow returns to.
   Every remote's keys stay alike: a key edit goes to each other remote's
   map too unless the owner sets it for this remote only, and a key already
   set differently stays that way unless they choose every remote. Saves go
   through /api/activity-save like every activity edit (touch-model). See docs/TOUCH_EDITOR.md and docs/HOME_ASSISTANT.md.
   The Sequences tab creates and edits the activity's sequences (commands,
   waits and Hold for, sequence-model.js); they save with everything else.
   Press modes (P11): Standard (hold repeats), One-shot self-long (exactly
   once), Short + Separate Long. Gestures resolve locally on the Touch
   (P18) and cannot use hub one-shot protection. */

import * as api from "../api.js";
import * as hub from "../state.js";
import {
  GESTURE_KEYS,
  LABEL_MAX,
  TOUCH_REMOTE,
  addButton,
  buildTouchControlsMapList,
  controlsSaveOutcome,
  gestureSimulation,
  hardKeysFor,
  hasRemoteMaps,
  isChanged,
  isKeyRemote,
  isScreenRemote,
  keyOn,
  keyRowsChanged,
  otherRemotes,
  holdAfterModeChange,
  holdAfterPressChange,
  isOneShotCommand,
  keyAssignments,
  moveButton,
  neighbourOf,
  readActivitySequenceDraft,
  readGestures,
  readHardKeys,
  readTouchScreen,
  recommendedPressMode,
  removeButton,
  sameKey,
  saveOutcome,
  saveTouchWithRebase,
  setCommand,
  setIcon,
  setLabel,
  setLongCommand,
  setPressMode,
  setSequence,
  touchSavePayload,
} from "./touch-model.js";
import { parseRfInfo } from "./remotes-model.js";
import {
  SEQUENCE_NAME_MAX,
  addSequence,
  moveStep,
  removeSequence,
  rowsWithSequenceName,
  rowsWithoutSequence,
  sequenceChoices,
  sequenceProblem,
  sequenceUsage,
  steppedDelay,
  updateSequence,
} from "./sequence-model.js";
import { HOLD_MAX_MS, holdSupported, steppedHold } from "../wizard-model.js";
import {
  confirmDialog,
  escapeHtml,
  icon,
  iconTile,
  openSheet,
  sectionLabel,
  setAppBar,
  snackbar,
  spinner,
} from "../ui/shell.js";
import {
  chipRowMarkup,
  followChipRow,
  scrollToRow,
  searchDeviceCommands,
  showPressedChip,
} from "./button-picker.js";
import {
  gestureWarningsForActivity,
  humanizeLabel,
  isHaDevice,
  sortPickerDevices,
} from "./remote-model.js";
import {
  cleanFunctionId,
  openScreenIconPicker,
  screenIcon,
  screenIconTile,
} from "./screen-icons.js";

/* A save publishes a new revision, and the Touch syncs by itself when it
   sees it. Its own Sync menu asks the cloud and fails offline. */
const SYNC_NOTE = "A remote with a screen picks up the change by itself. Until it does, a button you moved or changed can run its new action under its old label.";
/* A remote without a screen keeps nothing: the hub answers its keys from the saved map. */
const NO_SCREEN_NOTE = "A remote without a screen uses the change at once.";
const NUMBER_PAD_NOTE = "The number pad can't do a long press. Add an on-screen button with the digit instead.";
const ACTIVITIES_CHIP = "__activities__";
const SEQUENCES_CHIP = "__sequences__";

export function createTouchScreenView(section) {
  let activityId = "";
  let softDraft = null;
  let hardRows = [];
  let gestureRows = [];
  let seqDraft = null; // the activity's sequences (sequence-model.js)
  let baseMapText = "";
  let remote = TOUCH_REMOTE; // whose map: an EquadID with keys per activity
  let fromRemotes = false; // opened from Settings → Remotes
  let hardBase = ""; // the hard-key map text as read, for the save check
  let twins = []; // the other remotes' keys [{ remote, rows, readRows, base }], for each the hub has maps for
  let paired; // the radio's remotes by EquadID; undefined when unknown
  let savedTouch = false; // the last save changed a screen remote's map
  let activeTab = "soft"; // soft | hard | gestures | sequences
  let dirty = false;
  let saving = false;
  let saved = false;
  let blocked = "";
  let sheet = null;
  let showToken = 0;

  section.innerHTML = `<div class="wiz touch" id="touchRoot"></div>`;
  const root = section.querySelector("#touchRoot");

  const activityName = () => hub.activityName(hub.activityById(activityId));
  const isSmart = () => !isScreenRemote(remote); // keys only: no screen, no gestures
  const twinsChanged = () => twins.filter((t) => keyRowsChanged(t.readRows, t.rows));
  const touchChanged = () => isScreenRemote(remote) || twinsChanged().some((t) => isScreenRemote(t.remote));
  const syncNote = () => ((saved && !dirty ? savedTouch : touchChanged()) ? SYNC_NOTE : NO_SCREEN_NOTE);
  // Another remote's side shows when it's paired (or the radio couldn't say).
  const shownTwins = () => twins.filter((t) => paired === undefined || paired.has(t.remote));
  const twinHas = (t, key) => Boolean(keyOn(t.remote, key));
  // A remote without a screen needs a map of its own on the hub to model a new one on.
  const canEdit = () => (isSmart() ? hasRemoteMaps(hub.state.config, remote) : softDraft?.canCreate);

  /* What to call another remote: "the other remote" when it's the only one
     shown, else its name as the radio reports it. */
  const everyRemote = () => (shownTwins().length > 1 ? "all remotes" : "both remotes");

  function twinName(t) {
    if (shownTwins().length <= 1) return "the other remote";
    const short = paired?.get(t.remote)?.short;
    return short ? `the ${short}` : "another remote";
  }

  function readKeys() {
    const read = readHardKeys(hub.state.config, activityId, { remote });
    hardRows = read.rows;
    hardBase = read.base;
    twins = otherRemotes(hub.state.config, remote).map((other) => {
      const theirs = readHardKeys(hub.state.config, activityId, { remote: other });
      return { remote: other, rows: theirs.rows, readRows: structuredClone(theirs.rows), base: theirs.base };
    });
  }

  /* Another remote's row for one of this remote's keys. */
  function twinRow(t, key) {
    const name = keyOn(t.remote, key);
    return name ? t.rows.find((r) => r.buttonKey === name) ?? null : null;
  }

  /* Whether a key is alike on every shown remote that has it (none having it
     set counts), so an edit to it goes to all of them. A key no other shown
     remote has never mirrors. */
  function mirrors(key) {
    const others = shownTwins().filter((t) => twinHas(t, key));
    if (!others.length) return false;
    const mine = hardRows.find((r) => r.buttonKey === key);
    return others.every((t) => sameKey(mine, twinRow(t, key)));
  }

  /* Set (or with null, remove) a key on another remote, keeping its ButtonId. */
  function setTwinKey(t, key, row) {
    const name = keyOn(t.remote, key);
    if (!name) return;
    const kept = t.rows.find((r) => r.buttonKey === name);
    t.rows = t.rows.filter((r) => r.buttonKey !== name);
    if (row) t.rows.push({ ...structuredClone(row), key: name, buttonKey: name, buttonId: kept?.buttonId ?? null });
  }

  /* Carry this remote's change to `key` (from `before` to `after`, null for
     none) to the other remotes: with `all`, every shown remote takes it; a
     remote that isn't paired takes it only if it was alike, so it stays
     alike if it's paired later. */
  function applyToTwins(key, before, after, all) {
    if (!all) return;
    for (const t of twins) {
      if (!twinHas(t, key)) continue;
      const shown = paired === undefined || paired.has(t.remote);
      if (shown || sameKey(before, twinRow(t, key))) setTwinKey(t, key, after);
    }
  }

  function removeKey(key, all) {
    applyToTwins(key, hardRows.find((r) => r.buttonKey === key) ?? null, null, all);
    hardRows = hardRows.filter((r) => r.buttonKey !== key);
    markDirty();
  }

  /* Keys another shown remote has set that this remote has too but lacks. */
  function twinOnlyRows() {
    const seen = new Map();
    for (const t of shownTwins()) {
      for (const row of t.rows) {
        const key = keyOn(remote, row.buttonKey);
        if (!key || hardRows.some((h) => h.buttonKey === key) || seen.has(key)) continue;
        seen.set(key, { key, row, twin: t });
      }
    }
    return [...seen.values()].sort((a, b) => a.key.localeCompare(b.key));
  }

  async function loadPaired(token) {
    if (!twins.length) return;
    try {
      const reply = await api.getRemotes();
      if (token !== showToken || reply.pairing) return; // a pairing window is open: unknown
      const parsed = parseRfInfo(reply.reply, reply.modelOverrides);
      if (!parsed) return;
      paired = new Map(parsed.remotes.map((r) => [r.equadId, r]));
    } catch (_) {
      return; // unknown: every other remote's side stays shown
    }
    if (!section.hidden) render();
  }
  const roleIds = () => (hub.activityById(activityId)?.Roles ?? []).map((r) => String(r["DeviceId-"]));

  function actionSummary(action) {
    if (action.kind === "command") {
      const device = hub.deviceById(action.deviceId);
      return `${device ? device.name : "Missing device"} · ${action.command}`;
    }
    if (action.kind === "sequence") return action.name ? `Runs the sequence “${action.name}”` : "Runs a sequence";
    if (action.kind === "activity") return `Starts ${hub.activityName(hub.activityById(action.activityId))}`;
    return "Handled by the remote itself";
  }

  /* Names for keyAssignments (touch-model.js): a hard key's every action. */
  const keyNames = {
    device: (id) => hub.deviceById(id)?.name ?? "Missing device",
    activity: (id) => hub.activityName(hub.activityById(id)),
  };

  function pickerDevices() {
    const ids = roleIds();
    const all = hub.devices().filter((d) => d.commands.length);
    return sortPickerDevices(all, ids);
  }

  function longSummary(longPress) {
    if (!longPress) return "";
    if (longPress.kind === "activity") return `Starts ${hub.activityName(hub.activityById(longPress.activityId))}`;
    if (longPress.kind === "sequence") return longPress.name ? `Runs “${longPress.name}”` : "Runs a sequence";
    return longPress.command ?? "";
  }

  function pressModeSummary(row) {
    if (row.action?.kind !== "command" && row.action?.kind !== "sequence") return "";
    if (row.pressMode === "oneShot") return " · One-shot";
    if (row.pressMode === "custom" && row.longPress) return ` · Hold: ${longSummary(row.longPress)}`;
    return "";
  }

  function updateBar() {
    if (section.hidden) return;
    setAppBar({
      title: "Remote & HA controls",
      back: fromRemotes ? "remotes" : "activities",
      close: dirty,
      onBack: requestClose,
    });
  }

  function tabMarkup() {
    const sequencesTab = ["sequences", `Sequences (${seqDraft?.items.length ?? 0})`];
    // A remote without a screen has keys and sequences: no screen, no gestures.
    const tabs = isSmart()
      ? [["hard", `Keys (${hardRows.length})`], sequencesTab]
      : [["soft", "On-screen"], ["hard", `Hard keys (${hardRows.length})`], ["gestures", `Gestures (${gestureRows.length})`], sequencesTab];
    return `<div class="seg-tabs" role="tablist" aria-label="Control type">${tabs.map(([v, t]) => `<button type="button" role="tab" class="seg-tab" data-tab="${v}" aria-selected="${activeTab === v}">${t}</button>`).join("")}</div>`;
  }

  function softBody() {
    const intro = `<div class="wiz-intro"><h2 tabindex="-1">${escapeHtml(activityName())}</h2>
        <p>On-screen buttons in screen order. Toggles default to One-shot (exactly once). Gaps stay visible — new buttons fill the lowest free slot.</p></div>`;
    const syncNote = saved
      ? `<div class="notice notice-warn touch-sync" role="status"><strong>Saved to the hub.</strong> ${escapeHtml(SYNC_NOTE)}</div>`
      : "";
    if (!softDraft.canCreate) {
      return `${intro}<div class="m-empty">
          ${iconTile("info_outlined", { size: 64 })}
          <h2 class="m-empty-title">No remote with a screen on this hub</h2>
          <p class="m-empty-body">On-screen buttons need a remote with a screen that has synced with this hub at least once.</p>
        </div>`;
    }
    const list = softDraft.rows.length
      ? `<div class="m-list">${softDraft.rows.map(rowMarkup).join("")}</div>`
      : `<p class="list-note">No on-screen buttons yet.</p>`;
    const gapHint = (() => {
      const slots = softDraft.rows.map((r) => r.slot).sort((a, b) => a - b);
      const gaps = [];
      for (let i = 0; i < slots.length; i += 1) {
        if (slots[i] !== i + gaps.length) {
          // Find missing slots before this one.
          for (let s = (slots[i - 1] ?? -1) + 1; s < slots[i]; s += 1) gaps.push(s);
        }
      }
      // Simpler: lowest free slot.
      const used = new Set(slots);
      let free = 0;
      while (used.has(free)) free += 1;
      if (gaps.length || softDraft.rows.length === 0) return "";
      void gaps;
      return free > slots.length ? "" : "";
    })();
    void gapHint;
    return `${intro}${syncNote}${tabMarkup()}${list}
      <button type="button" class="wiz-add" data-act="add" aria-haspopup="dialog"${saving ? " disabled" : ""}>${icon("add")}<span>Add a button</span></button>
      ${keptNote()}
      ${dirty ? `<p class="wiz-hint">${escapeHtml(`Nothing reaches the hub until you save. ${SYNC_NOTE}`)}</p>` : ""}`;
  }

  function rowMarkup(row) {
    const label = row.label || "No label";
    const position = `<span class="touch-slot" title="Slot ${row.slot}" aria-hidden="true">${row.slot + 1}</span>`;
    if (row.locked) {
      return `<div class="m-row touch-row is-locked">
          ${position}
          <span class="m-row-text">
            <span class="m-row-title">${escapeHtml(label)}</span>
            <span class="m-row-sub">${escapeHtml(actionSummary(row.action))} · kept as it is</span>
          </span>
        </div>`;
    }
    const up = neighbourOf(softDraft, row.key, -1);
    const down = neighbourOf(softDraft, row.key, 1);
    return `<div class="m-row touch-row">
        ${position}
        <button type="button" class="touch-main" data-edit="${escapeHtml(row.key)}" aria-haspopup="dialog">
          <span class="m-row-text">
            <span class="m-row-title">${escapeHtml(label)}</span>
            <span class="m-row-sub">${escapeHtml(actionSummary(row.action))}${escapeHtml(pressModeSummary(row))}</span>
          </span>
        </button>
        <span class="touch-move">
          <button type="button" class="icon-btn" data-move="${escapeHtml(row.key)}" data-step="-1" aria-label="${escapeHtml(`Move ${label} up`)}"${up && !saving ? "" : " disabled"}>${icon("keyboard_arrow_up")}</button>
          <button type="button" class="icon-btn" data-move="${escapeHtml(row.key)}" data-step="1" aria-label="${escapeHtml(`Move ${label} down`)}"${down && !saving ? "" : " disabled"}>${icon("keyboard_arrow_down")}</button>
        </span>
      </div>`;
  }

  function keptNote() {
    const kept = softDraft.kept.numberPad
      ? `<p class="wiz-hint">This screen also has the number pad. It stays as it is. Hard keys, gestures and sequences have their own tabs above.</p>`
      : "";
    return `${kept}<p class="wiz-hint">${escapeHtml(NUMBER_PAD_NOTE)}</p>`;
  }

  function hardBody() {
    const intro = `<div class="wiz-intro"><h2 tabindex="-1">${escapeHtml(activityName())}</h2>
        <p>${shownTwins().length
          ? `Keys work the same on ${everyRemote()} unless you set one for this remote only`
          : "This remote's keys in this activity"}. Any device works — <strong>Extra</strong> keys are not powered by the activity. Toggles default to One-shot.</p></div>`;
    const savedNote = saved
      ? `<div class="notice notice-warn touch-sync" role="status"><strong>Saved to the hub.</strong> ${escapeHtml(syncNote())}</div>`
      : "";
    if (!canEdit()) return `${intro}<p class="list-note">${isSmart() ? "This hub has no keys for this remote yet." : "No remote with a screen on this hub."}</p>`;
    const ids = roleIds();
    const list = hardRows.length
      ? `<div class="m-list">${hardRows.map((r) => {
        // A sequence names no device of its own, so it is never an extra control.
        const extra = r.action?.kind === "command" && !ids.includes(String(r.action.deviceId));
        // Every action the key has, on one line: nothing assigned is left out (#548).
        const assigned = keyAssignments(r, keyNames).join(" · ");
        // A key other remotes have but set differently is this remote's alone.
        const own = shownTwins().some((t) => twinHas(t, r.buttonKey)) && !mirrors(r.buttonKey);
        const twinNote = own
          ? shownTwins()
            .filter((t) => twinHas(t, r.buttonKey) && !sameKey(r, twinRow(t, r.buttonKey)))
            .map((t) => {
              const theirs = twinRow(t, r.buttonKey);
              if (!theirs) return ` · Not on ${twinName(t)}`;
              return ` · On ${twinName(t)}: ${theirs.action?.kind === "command" || theirs.action?.kind === "sequence" ? actionSummary(theirs.action) + pressModeSummary(theirs) : "something else"}`;
            }).join("")
          : "";
        return `<div class="m-row touch-row">
            <button type="button" class="touch-main" data-hedit="${escapeHtml(r.buttonKey)}" aria-haspopup="dialog">
              <span class="m-row-text">
                <span class="m-row-title">${escapeHtml(r.buttonKey)}${extra ? ` <span class="chip">Extra</span>` : ""}${own ? ` <span class="chip">This remote only</span>` : ""}</span>
                <span class="m-row-sub">${escapeHtml(assigned)}${extra ? " · extra control" : ""}${escapeHtml(twinNote)}</span>
              </span>
            </button>
            <button type="button" class="icon-btn" data-hremove="${escapeHtml(r.buttonKey)}" aria-label="Remove ${escapeHtml(r.buttonKey)}" ${saving ? " disabled" : ""}>${icon("delete_outlined")}</button>
          </div>`;
      }).join("")}</div>`
      : isSmart()
        // Saving the activity copies its keys to every remote without a screen that has none.
        ? `<p class="list-note">No keys mapped on this remote yet. To give it this activity's keys, open the activity from Activities with ⋮ → Edit and save it. Or add keys here.</p>`
        : `<p class="list-note">No keys mapped on this remote yet. Add the ones this activity uses.</p>`;
    const missing = hardKeysFor(remote).filter((k) => !hardRows.some((r) => r.buttonKey === k));
    const addHint = missing.length
      ? `<p class="wiz-hint">Unmapped: ${missing.slice(0, 8).join(", ")}${missing.length > 8 ? ` +${missing.length - 8} more` : ""}.${shownTwins().length ? ` Keys you add go on ${everyRemote()} unless you choose this remote only.` : ""}</p>`
      : "";
    const lacking = shownTwins().filter((t) => hardRows.some((r) => !twinHas(t, r.buttonKey)));
    const numbersNote = isScreenRemote(remote)
      ? `<p class="wiz-hint">${escapeHtml(NUMBER_PAD_NOTE)}</p>`
      : !lacking.length ? ""
        : shownTwins().length === 1
          ? `<p class="wiz-hint">The other remote has no number keys, so those are this remote's alone.</p>`
          : `<p class="wiz-hint">Remotes with a screen have no number keys, so those stay off them.</p>`;
    const theirsOnly = twinOnlyRows();
    const theirsList = theirsOnly.length
      ? `${sectionLabel(shownTwins().length > 1 ? "Only on other remotes" : "Only on the other remote")}
        <div class="m-list">${theirsOnly.map(({ row, key, twin }) => {
          const where = shownTwins().length > 1 ? ` · on ${twinName(twin)}` : "";
          return row.action?.kind === "command" || row.action?.kind === "sequence"
            ? `<div class="m-row touch-row"><button type="button" class="touch-main" data-htwin="${escapeHtml(key)}" aria-haspopup="dialog">
              <span class="m-row-text"><span class="m-row-title">${escapeHtml(key)}</span>
              <span class="m-row-sub">${escapeHtml(`${actionSummary(row.action)}${pressModeSummary(row)}${where} · not on this remote`)}</span></span></button></div>`
            : `<div class="m-row touch-row is-locked"><span class="m-row-text"><span class="m-row-title">${escapeHtml(key)}</span>
              <span class="m-row-sub">${escapeHtml(`${actionSummary(row.action)} · set it on ${twinName(twin)}`)}</span></span></div>`;
        }).join("")}</div>
        ${theirsOnly.some(({ row }) => row.action?.kind === "command" || row.action?.kind === "sequence")
          ? `<button type="button" class="btn btn-outlined" data-act="htake"${saving ? " disabled" : ""}>Add these here too</button>`
          : ""}`
      : "";
    return `${intro}${savedNote}${tabMarkup()}${list}
      <button type="button" class="wiz-add" data-act="hadd" aria-haspopup="dialog"${saving ? " disabled" : ""}>${icon("add")}<span>Add a key</span></button>
      ${addHint}${numbersNote}${theirsList}
      ${dirty ? `<p class="wiz-hint">${escapeHtml(`Nothing reaches the hub until you save. ${syncNote()}`)}</p>` : ""}`;
  }

  function gestureBody() {
    const intro = `<div class="wiz-intro"><h2 tabindex="-1">${escapeHtml(activityName())}</h2>
        <p>Swipes and taps resolve on the remote against the target device's own screen. Plain swipes release in ~200ms (single execution); hold-swipes ramp. Toggles on gestures can double-fire — prefer On/Off or Up/Down.</p></div>`;
    const syncNote = saved
      ? `<div class="notice notice-warn touch-sync" role="status"><strong>Saved to the hub.</strong> ${escapeHtml(SYNC_NOTE)}</div>`
      : "";
    if (!softDraft.canCreate) return `${intro}<p class="list-note">No remote with a screen on this hub.</p>`;
    const warnings = gestureWarningsForActivity(hub.state.config.mapList, activityId);
    const warnByKey = new Map();
    for (const w of warnings) {
      if (!warnByKey.has(w.key)) warnByKey.set(w.key, []);
      warnByKey.get(w.key).push(w.message);
    }
    const list = gestureRows.length
      ? `<div class="m-list">${gestureRows.map((r) => {
        const sim = gestureSimulation({ mapList: hub.state.config.mapList, activityList: hub.state.config.activityList }, activityId, r.gestureKey);
        void sim;
        // Simulate against the draft (unsaved) by building a temp mapList.
        const status = simulateAgainstDraft(r.gestureKey);
        const warns = warnByKey.get(r.gestureKey) ?? [];
        const extraWarn = status.warnings ?? [];
        const allWarn = [...warns, ...extraWarn.filter((w) => !warns.includes(w))];
        return `<div class="m-row touch-row">
            <button type="button" class="touch-main" data-gedit="${escapeHtml(r.gestureKey)}" aria-haspopup="dialog">
              <span class="m-row-text">
                <span class="m-row-title">${escapeHtml(r.gestureKey)}</span>
                <span class="m-row-sub">${escapeHtml(r.action?.kind === "command" ? actionSummary(r.action) : "Not set")}${r.longPress ? ` · Hold: ${r.longPress.command}` : ""}${r.doublePress ? ` · Double: ${r.doublePress.CommandName ?? "set"}` : ""}</span>
                ${status.ok ? `<span class="m-row-sub">Resolves to ${status.resolved} ${status.hardKey ?? ""} on device ${status.deviceId ?? ""} ✓</span>` : `<span class="m-row-sub" style="color:var(--warning)">⚠ ${escapeHtml(status.warnings?.[0] ?? "Won't work yet")}</span>`}
                ${allWarn.slice(0, 1).map((w) => `<span class="m-row-sub">${escapeHtml(w)}</span>`).join("")}
              </span>
            </button>
            <span class="touch-move">
              ${status.reason === "hard-gate-blocked" && status.hardKey ? `<button type="button" class="icon-btn" data-gfix="${escapeHtml(r.gestureKey)}" title="Add hard key ${escapeHtml(status.hardKey)} to this activity" aria-label="Fix ${escapeHtml(r.gestureKey)} by adding ${escapeHtml(status.hardKey)}">${icon("build_outlined")}</button>` : ""}
              <button type="button" class="icon-btn" data-gremove="${escapeHtml(r.gestureKey)}" aria-label="Remove ${escapeHtml(r.gestureKey)}">${icon("delete_outlined")}</button>
            </span>
          </div>`;
      }).join("")}</div>`
      : `<p class="list-note">No gestures yet. Swipes are great for brightness/volume (Up/Down) and discrete On/Off (Right/Left).</p>`;
    const unused = GESTURE_KEYS.filter((k) => !gestureRows.some((r) => r.gestureKey === k));
    return `${intro}${syncNote}${tabMarkup()}${list}
      ${unused.length ? `<button type="button" class="wiz-add" data-act="gadd" aria-haspopup="dialog"${saving ? " disabled" : ""}>${icon("add")}<span>Add a gesture (${unused.join(", ")})</span></button>` : `<p class="wiz-hint">All five gestures are mapped. Tap can also carry Hold and Double-tap actions.</p>`}
      ${dirty ? `<p class="wiz-hint">${escapeHtml(`Nothing reaches the hub until you save. ${SYNC_NOTE}`)}</p>` : ""}`;
  }


  /* -- sequences -------------------------------------------------------------
     Named lists of commands and waits, as in the app: add, remove and reorder
     steps, set a wait, and hold a command (Hold for, #248). A sequence whose
     steps this editor can't show is listed and kept exactly as it is. */

  const stepSeconds = (value) => `${Number.isInteger(value) ? value : value.toFixed(1)} s`;

  function stepSummary(step, byId) {
    if (step.kind === "delay") return `Wait ${stepSeconds(step.seconds)}`;
    const base = `${byId.get(step.deviceId)?.name ?? "Device"} · ${step.command}`;
    return step.holdMs != null ? `${base} · hold ${stepSeconds(step.holdMs / 1000)}` : base;
  }

  function sequencesBody() {
    const intro = `<div class="wiz-intro"><h2 tabindex="-1">${escapeHtml(activityName())}</h2>
        <p>A sequence runs several commands in order, with waits between them. For example: Home, wait 2 s, open an app. Any button or key in this activity can run one.</p></div>`;
    const savedNote = saved
      ? `<div class="notice notice-warn touch-sync" role="status"><strong>Saved to the hub.</strong> ${escapeHtml(syncNote())}</div>`
      : "";
    if (!canEdit()) return `${intro}${tabMarkup()}<p class="list-note">${isSmart() ? "This hub has no keys for this remote yet." : "No remote with a screen on this hub."}</p>`;
    const byId = new Map(hub.devices().map((d) => [d.id, d]));
    const list = seqDraft.items.length
      ? `<div class="m-list">${seqDraft.items.map((item) => {
        const title = item.name || `Sequence ${item.key}`;
        if (!item.steps) {
          return `<div class="m-row touch-row is-locked">
              <span class="m-row-text">
                <span class="m-row-title">${escapeHtml(title)}</span>
                <span class="m-row-sub">Has steps Melodious can't edit · kept as it is</span>
              </span>
            </div>`;
        }
        const count = `${item.steps.length} step${item.steps.length === 1 ? "" : "s"}`;
        return `<div class="m-row touch-row">
            <button type="button" class="touch-main" data-sedit="${escapeHtml(item.key)}" aria-haspopup="dialog">
              <span class="m-row-text">
                <span class="m-row-title">${escapeHtml(title)}</span>
                <span class="m-row-sub">${escapeHtml(`${count}: ${item.steps.map((st) => stepSummary(st, byId)).join(", ")}`)}</span>
              </span>
            </button>
          </div>`;
      }).join("")}</div>`
      : `<p class="list-note">No sequences yet.</p>`;
    return `${intro}${savedNote}${tabMarkup()}${list}
      <button type="button" class="wiz-add" data-act="sadd" aria-haspopup="dialog"${saving ? " disabled" : ""}>${icon("add")}<span>New sequence</span></button>
      <p class="wiz-hint">To run a sequence, pick "Run a sequence" for a key${isSmart() ? "" : " under Hard keys, or as an on-screen button's hold action"}.</p>
      ${dirty ? `<p class="wiz-hint">${escapeHtml(`Nothing reaches the hub until you save. ${syncNote()}`)}</p>` : ""}`;
  }

  /* Every editor row list, so a deleted or renamed sequence leaves none stale. */
  function mapSequenceRows(change) {
    softDraft = { ...softDraft, rows: change(softDraft.rows) };
    hardRows = change(hardRows);
    for (const t of twins) t.rows = change(t.rows);
  }

  function openSequenceSheet(key) {
    sheet?.close();
    const item = key ? seqDraft.items.find((i) => i.key === key) : null;
    if (key && !item?.steps) return;
    const devices = pickerDevices();
    const byId = new Map(hub.devices().map((d) => [d.id, d]));
    let name = item?.name ?? "";
    let steps = item ? item.steps.map((st) => ({ ...st })) : [];
    let adding = false; // the command picker is showing
    let deviceId = devices[0]?.id ?? "";
    let query = "";

    const opened = openSheet({
      label: item ? `Sequence ${item.name}` : "New sequence",
      className: "pick-sheet",
      onClose: () => {
        if (sheet === opened) sheet = null;
        if (!sheet) root.querySelector(key ? `[data-sedit="${CSS.escape(key)}"]` : '[data-act="sadd"]')?.focus();
      },
      render: (content, close) => {
        content.innerHTML = `<div class="pick-head">
            <h2 class="sheet-title" tabindex="-1" autofocus>${item ? "Edit sequence" : "New sequence"}</h2>
            ${item ? `<button type="button" class="btn btn-text is-destructive" data-seq="delete">Delete</button>` : ""}
            <button type="button" class="btn btn-filled btn-sm" data-seq="done">Done</button>
          </div>
          <div class="pick-scroll" data-pick-scroll-area>
            <div data-seq-edit>
              <div class="pick-meta">
                <div class="wiz-field">
                  <label for="seqName">Name</label>
                  <input id="seqName" maxlength="${SEQUENCE_NAME_MAX}" autocomplete="off" value="${escapeHtml(name)}">
                </div>
              </div>
              <div data-seq-steps></div>
              <div class="wiz-step-add">
                <button type="button" class="btn btn-outlined" data-seq="add-command">+ Command</button>
                <button type="button" class="btn btn-outlined" data-seq="add-wait">+ Wait</button>
              </div>
              <p class="wiz-hint">Steps run top to bottom. Hold for keeps a command pressed. The hub stays busy for the whole hold, so holds are capped at 5 seconds.</p>
              <p class="wiz-hint" data-seq-problem role="status"></p>
            </div>
            <div data-seq-picker hidden>
              <div class="pick-meta">
                <p class="pick-now">Pick a command to add</p>
                <button type="button" class="btn btn-text" data-seq="cancel-add">Cancel</button>
              </div>
              <div class="pick-top">
                ${chipRowMarkup({ attr: "data-seq-devices", label: "Device" })}
                <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-seq-search placeholder="Search commands" aria-label="Search commands" autocomplete="off"></label>
              </div>
              <div class="pick-list" data-seq-list></div>
            </div>
          </div>`;
        const $ = (selector) => content.querySelector(selector);
        const scroller = $("[data-pick-scroll-area]");

        function holdMarkup(step, index) {
          const supported = holdSupported(byId.get(step.deviceId), step.command);
          const value = step.holdMs == null ? "Off" : stepSeconds(step.holdMs / 1000);
          return `<span class="wiz-hold">Hold for
              <span class="wiz-stepper" role="group" aria-label="${escapeHtml(`Hold ${step.command} for`)}">
                <button type="button" class="icon-btn" data-seq-hold="${index}" data-seq-dir="-1" aria-label="${escapeHtml(`Hold for less, now ${value}`)}"${supported && step.holdMs != null ? "" : " disabled"}>${icon("remove")}</button>
                <span class="wiz-hold-value">${escapeHtml(value)}</span>
                <button type="button" class="icon-btn" data-seq-hold="${index}" data-seq-dir="1" aria-label="${escapeHtml(`Hold for longer, now ${value}`)}"${supported && (step.holdMs ?? 0) < HOLD_MAX_MS ? "" : " disabled"}>${icon("add")}</button>
              </span>
            </span>
            ${supported ? "" : `<span class="wiz-hold-note">Hold time works with IR and Bluetooth devices.</span>`}`;
        }

        function drawSteps() {
          const rows = steps.map((step, i) => {
            const tools = `<button type="button" class="icon-btn" data-seq-move="${i}" data-seq-dir="-1" aria-label="${escapeHtml(`Move step ${i + 1} up`)}"${i > 0 ? "" : " disabled"}>${icon("keyboard_arrow_up")}</button>
                <button type="button" class="icon-btn" data-seq-move="${i}" data-seq-dir="1" aria-label="${escapeHtml(`Move step ${i + 1} down`)}"${i < steps.length - 1 ? "" : " disabled"}>${icon("keyboard_arrow_down")}</button>
                <button type="button" class="icon-btn" data-seq-remove="${i}" aria-label="${escapeHtml(`Remove step ${i + 1}`)}">${icon("close")}</button>`;
            if (step.kind === "delay") {
              const value = stepSeconds(step.seconds);
              return `<div class="m-row wiz-step">
                  <span class="wiz-power-pos" aria-hidden="true">${i + 1}</span>
                  <span class="m-row-text"><span class="m-row-title">Wait</span></span>
                  <span class="wiz-stepper" role="group" aria-label="${escapeHtml(`Wait for step ${i + 1}`)}">
                    <button type="button" class="icon-btn" data-seq-delay="${i}" data-seq-dir="-1" aria-label="${escapeHtml(`Wait less, now ${value}`)}"${step.seconds > 0.5 ? "" : " disabled"}>${icon("remove")}</button>
                    <span class="wiz-hold-value">${escapeHtml(value)}</span>
                    <button type="button" class="icon-btn" data-seq-delay="${i}" data-seq-dir="1" aria-label="${escapeHtml(`Wait longer, now ${value}`)}"${step.seconds < 30 ? "" : " disabled"}>${icon("add")}</button>
                  </span>
                  ${tools}
                </div>`;
            }
            return `<div class="m-row wiz-step">
                <span class="wiz-power-pos" aria-hidden="true">${i + 1}</span>
                <span class="m-row-text">
                  <span class="m-row-title">${escapeHtml(`${byId.get(step.deviceId)?.name ?? "Device"} · ${step.command}`)}</span>
                  <span class="m-row-sub">${holdMarkup(step, i)}</span>
                </span>
                ${tools}
              </div>`;
          }).join("");
          $("[data-seq-steps]").innerHTML = steps.length
            ? `<div class="m-list">${rows}</div>`
            : `<p class="list-note">Add commands and waits. They run top to bottom.</p>`;
          $("[data-seq-problem]").textContent = "";
        }

        function drawPicker() {
          $("[data-seq-edit]").hidden = adding;
          $("[data-seq-picker]").hidden = !adding;
          if (!adding) return;
          $("[data-seq-devices]").innerHTML = devices.map((d) =>
            `<button type="button" class="chip" data-seq-device="${escapeHtml(d.id)}" aria-pressed="${d.id === deviceId}">${escapeHtml(d.name)}</button>`).join("");
          const q = query.trim();
          const matches = searchDeviceCommands(devices, deviceId, q);
          $("[data-seq-list]").innerHTML = !devices.length
            ? `<p class="list-note">This hub has no devices with commands yet.</p>`
            : matches.length
              ? matches.map(({ device, command, index, label: rowLabel }) =>
                `<button type="button" class="pick-row" data-seq-chip="${escapeHtml(device.id)}" data-seq-command="${index}"><span>${escapeHtml(rowLabel)}</span></button>`).join("")
              : `<p class="list-note">Nothing matches “${escapeHtml(q)}”.</p>`;
        }

        /* A stepper redraws its row; keep the keyboard on the button that was pressed. */
        function refocus(attr, index, dir) {
          const again = content.querySelector(`[${attr}="${index}"][data-seq-dir="${dir}"]`);
          (again && !again.disabled ? again : content.querySelector(`[${attr}="${index}"]:not(:disabled)`))?.focus();
        }

        function done() {
          const problem = sequenceProblem({ name, steps });
          if (problem) {
            $("[data-seq-problem]").textContent = problem;
            return;
          }
          try {
            seqDraft = item ? updateSequence(seqDraft, item.key, { name, steps }) : addSequence(seqDraft, { name, steps });
          } catch (error) {
            $("[data-seq-problem]").textContent = error.message;
            return;
          }
          if (item) {
            const now = seqDraft.items.find((i) => i.key === item.key);
            mapSequenceRows((rows) => rowsWithSequenceName(rows, [item.key, ...item.ids], now.name));
          }
          markDirty();
          close();
        }

        async function remove() {
          const ids = [item.key, ...item.ids];
          const usesIn = (rows) => (rows ?? []).filter((r) => r.action?.kind === "sequence" && ids.includes(String(r.action.sequenceId))).length;
          const stored = sequenceUsage(hub.state.config, activityId, item);
          const presses = Math.max(stored.presses, usesIn(softDraft.rows) + usesIn(hardRows) + twins.reduce((n, t) => n + usesIn(t.rows), 0));
          if (presses || stored.holds) {
            const parts = [
              presses && `${presses} button${presses === 1 ? "" : "s"} or key${presses === 1 ? "" : "s"} that run${presses === 1 ? "s" : ""} it will be removed too`,
              stored.holds && `${stored.holds} hold action${stored.holds === 1 ? "" : "s"} that run${stored.holds === 1 ? "s" : ""} it will be cleared`,
            ].filter(Boolean);
            const ok = await confirmDialog({
              title: `Delete “${item.name || "this sequence"}”?`,
              text: `${parts.join(", and ")}.`.replace(/^./, (c) => c.toUpperCase()),
              confirmLabel: "Delete",
              destructive: true,
            });
            if (!ok) return;
          }
          seqDraft = removeSequence(seqDraft, item.key);
          mapSequenceRows((rows) => rowsWithoutSequence(rows, ids));
          markDirty();
          close();
        }

        content.addEventListener("click", (event) => {
          const dirOf = (el) => Number(el.dataset.seqDir);
          const move = event.target.closest("[data-seq-move]");
          if (move) {
            const index = Number(move.dataset.seqMove);
            steps = moveStep(steps, index, dirOf(move));
            drawSteps();
            refocus("data-seq-move", index + dirOf(move), dirOf(move));
            return;
          }
          const removeStep = event.target.closest("[data-seq-remove]");
          if (removeStep) {
            steps = steps.filter((_, i) => i !== Number(removeStep.dataset.seqRemove));
            drawSteps();
            $('[data-seq="add-command"]').focus();
            return;
          }
          const delay = event.target.closest("[data-seq-delay]");
          if (delay) {
            const index = Number(delay.dataset.seqDelay);
            steps = steps.map((st, i) => (i === index && st.kind === "delay" ? { ...st, seconds: steppedDelay(st.seconds, dirOf(delay)) } : st));
            drawSteps();
            refocus("data-seq-delay", index, dirOf(delay));
            return;
          }
          const hold = event.target.closest("[data-seq-hold]");
          if (hold) {
            const index = Number(hold.dataset.seqHold);
            steps = steps.map((st, i) => (i === index && st.kind === "command" ? { ...st, holdMs: steppedHold(st.holdMs, dirOf(hold)) } : st));
            drawSteps();
            refocus("data-seq-hold", index, dirOf(hold));
            return;
          }
          const chip = event.target.closest("[data-seq-device]");
          if (chip) {
            deviceId = chip.dataset.seqDevice;
            if (query) {
              query = "";
              $("[data-seq-search]").value = "";
            }
            drawPicker();
            showPressedChip(content.querySelector("[data-seq-picker] .pick-top"));
            return;
          }
          const commandRow = event.target.closest("[data-seq-command]");
          if (commandRow) {
            const device = devices.find((d) => d.id === (commandRow.dataset.seqChip ?? deviceId));
            const command = device?.commands[Number(commandRow.dataset.seqCommand)];
            if (!command) return;
            steps = [...steps, { kind: "command", deviceId: device.id, command: command.name, functionId: command.functionId ?? 0, holdMs: null }];
            adding = false;
            drawPicker();
            drawSteps();
            $('[data-seq="add-command"]').focus();
            return;
          }
          const act = event.target.closest("[data-seq]")?.dataset.seq;
          if (act === "add-command") {
            adding = true;
            query = "";
            $("[data-seq-search]").value = "";
            drawPicker();
            scroller.scrollTop = 0;
            $("[data-seq-search]").focus();
          } else if (act === "cancel-add") {
            adding = false;
            drawPicker();
            $('[data-seq="add-command"]').focus();
          } else if (act === "add-wait") {
            steps = [...steps, { kind: "delay", seconds: 1 }];
            drawSteps();
          } else if (act === "done") {
            if (adding) {
              adding = false;
              drawPicker();
            } else done();
          } else if (act === "delete" && item) remove();
        });

        content.addEventListener("input", (event) => {
          if (event.target.id === "seqName") {
            name = event.target.value;
            $("[data-seq-problem]").textContent = "";
          } else if (event.target.matches("[data-seq-search]")) {
            query = event.target.value;
            drawPicker();
          }
        });

        content.addEventListener("keydown", (event) => {
          if (event.target.id === "seqName" && event.key === "Enter") {
            event.preventDefault();
            done();
          }
        });

        followChipRow(content, scroller);
        drawSteps();
        drawPicker();
      },
    });
    sheet = opened;
  }

  function simulateAgainstDraft(gestureKey) {
    // Build a temp config with the draft's gestures/hard keys applied, then simulate.
    try {
      const mapList = buildTouchControlsMapList(hub.state.config, {
        soft: softDraft,
        hard: { rows: hardRows },
        gestures: { rows: gestureRows },
        sequences: seqDraft,
      });
      return gestureSimulation({ mapList, activityList: hub.state.config.activityList }, activityId, gestureKey);
    } catch (_) {
      return gestureSimulation({ mapList: hub.state.config.mapList, activityList: hub.state.config.activityList }, activityId, gestureKey);
    }
  }

  function bodyMarkup() {
    if (activeTab === "hard") return hardBody();
    if (activeTab === "gestures") return gestureBody();
    if (activeTab === "sequences") return sequencesBody();
    return softBody();
  }

  function footMarkup() {
    if (!canEdit()) return "";
    return `<div class="wiz-foot">
        <button type="button" class="btn btn-outlined" data-act="undo"${dirty && !saving ? "" : " disabled"}>Undo changes</button>
        <button type="button" class="btn btn-filled${saving ? " is-busy" : ""}" data-act="save"${dirty && !saving ? "" : " disabled"}${saving ? ' aria-busy="true"' : ""}>
          ${saving ? `${spinner()}Saving to hub…` : "Save to hub"}
        </button>
      </div>`;
  }

  function render() {
    updateBar();
    if (blocked || !softDraft) return;
    root.innerHTML = `<div class="wiz-body">${bodyMarkup()}</div>${footMarkup()}`;
  }

  function renderBlocked(kind) {
    blocked = kind;
    updateBar();
    root.innerHTML = kind === "missing"
      ? `<div class="m-empty">
          ${iconTile("info_outlined", { size: 64 })}
          <h2 class="m-empty-title">This activity isn't on the hub any more</h2>
          <p class="m-empty-body">It may have been deleted from another screen.</p>
          <a class="btn btn-filled" href="#activities">Back to activities</a>
        </div>`
      : `<div class="m-empty">
          ${iconTile("wifi_off", { size: 64, tone: "error" })}
          <h2 class="m-empty-title">Can't reach your hub</h2>
          <p class="m-empty-body">${escapeHtml(hub.state.configError?.message || "The hub didn't answer.")}</p>
          <button type="button" class="btn btn-filled" data-act="retry">Try again</button>
        </div>`;
  }

  function markDirty() {
    dirty = true;
    render();
  }

  function applySoft(edit) {
    try {
      softDraft = edit(softDraft);
    } catch (error) {
      snackbar(error.message, { error: true });
      return false;
    }
    markDirty();
    return true;
  }

  function currentPayload(config = hub.state.config) {
    const twinEdits = twinsChanged().map((t) => ({ remote: t.remote, rows: t.rows, base: t.base }));
    const mapList = isSmart()
      ? buildTouchControlsMapList(config, { hard: { activityId, rows: hardRows, base: hardBase }, twins: twinEdits, sequences: seqDraft }, { remote })
      : buildTouchControlsMapList(config, {
        soft: softDraft,
        hard: { rows: hardRows },
        gestures: { rows: gestureRows },
        twins: twinEdits,
        sequences: seqDraft,
      });
    return {
      baseRevision: config.revision,
      activityList: JSON.parse(JSON.stringify(config.activityList)),
      mapList,
      functionList: JSON.parse(JSON.stringify(config.functionList)),
    };
  }

  /* The icons the remote draws for a button (#310): a preview grid in its
     own sheet over the button sheet. */
  function openIconPicker({ current, onPick }) {
    return openScreenIconPicker({ current, onPick });
  }

  function openSoftButtonSheet(key) {
    sheet?.close();
    const row = key ? softDraft.rows.find((r) => r.key === key) : null;
    const devices = pickerDevices();
    let label = row ? row.label : "";
    let labelTouched = Boolean(row);
    let pick = row?.action.kind === "command"
      ? { deviceId: row.action.deviceId, command: row.action.command, functionId: row.action.functionId }
      : null;
    // A sequence press (#465): runs on tap, like a hard key's sequence press.
    let seqPick = row?.action.kind === "sequence" ? { ...row.action } : null;
    let seqList = Boolean(seqPick); // the press list shows sequences (the "Run a sequence" chip)
    // The icon the button shows; picking a command again resets it to that command's own.
    let iconId = pick ? cleanFunctionId(pick.functionId) : 0;
    let pressMode = row?.pressMode ?? (pick ? recommendedPressMode(pick.command) : "standard");
    if (seqPick && pressMode === "oneShot") pressMode = "standard";
    let longPick = row?.longPress ? { ...row.longPress } : null;
    let holdKept = false; // the press changed and its own hold stayed (#548)
    const longActivities = hub.activities();
    const longSequences = sequenceChoices(seqDraft);
    let deviceId = devices.some((d) => d.id === pick?.deviceId) ? pick.deviceId : devices[0]?.id ?? "";
    let longChip = longPick?.kind === "activity"
      ? ACTIVITIES_CHIP
      : longPick?.kind === "sequence"
        ? SEQUENCES_CHIP
        : devices.some((d) => d.id === longPick?.deviceId)
          ? longPick.deviceId
          : deviceId;
    let query = "";
    let longQuery = "";

    const opened = openSheet({
      label: row ? `Button ${row.label}` : "New button",
      className: "pick-sheet",
      onClose: () => {
        if (sheet === opened) sheet = null;
        if (!sheet) root.querySelector(key ? `[data-edit="${CSS.escape(key)}"]` : '[data-act="add"]')?.focus();
      },
      render: (content, close) => {
        content.innerHTML = `<div class="pick-head">
            <h2 class="sheet-title" tabindex="-1" autofocus>${row ? "Edit button" : "New button"}</h2>
            ${row ? `<button type="button" class="btn btn-text is-destructive" data-sheet="remove">Remove</button>` : ""}
            <button type="button" class="btn btn-filled btn-sm" data-sheet="done">Done</button>
          </div>
          <div class="pick-scroll" data-pick-scroll-area>
            <div class="pick-meta">
              <div class="wiz-field">
                <label for="touchLabel">Label on the remote</label>
                <input id="touchLabel" maxlength="${LABEL_MAX}" autocomplete="off" value="${escapeHtml(label)}">
              </div>
              <div class="wiz-field">
                <span class="wiz-label" id="touchIconLabel">Icon on the remote</span>
                <button type="button" class="btn btn-outlined touch-icon" data-pick-icon aria-labelledby="touchIconLabel"${pick ? "" : " disabled"}>
                  <span data-pick-icon-tile></span><span data-pick-icon-name></span>
                </button>
              </div>
              <p class="pick-now" data-pick-now></p>
              <div class="m-chips" role="group" aria-label="Press behaviour" data-pick-mode></div>
              <p class="wiz-hint" data-pick-hint></p>
            </div>
            <div class="pick-top">
              ${chipRowMarkup({ attr: "data-pick-chips", label: "Device" })}
              <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-pick-search placeholder="Search commands" aria-label="Search commands" autocomplete="off"></label>
            </div>
            <div class="pick-list" data-pick-list></div>
            <div class="pick-long" data-pick-long style="display:none"></div>
          </div>`;
        const $ = (selector) => content.querySelector(selector);
        const scroller = $("[data-pick-scroll-area]");

        function drawTop() {
          const ids = roleIds();
          $("[data-pick-now]").textContent = seqPick
            ? `Sends: ${actionSummary(seqPick)}${pressMode === "custom" && longPick ? ` + Hold ${longSummary(longPick)}` : ""}`
            : pick
              ? `Sends: ${actionSummary({ kind: "command", ...pick })}${pressMode === "oneShot" ? " (One-shot)" : pressMode === "custom" && longPick ? ` + Hold ${longSummary(longPick)}` : ""}${ids.includes(String(pick.deviceId)) ? "" : " [Extra]"}`
              : row && row.action.kind !== "command" && row.action.kind !== "sequence"
                ? `${actionSummary(row.action)}. Pick a command to send instead.`
                : "Pick the command it sends.";
          const modes = seqPick
            ? [["standard", "Standard"], ["custom", "Separate Hold"]]
            : [["standard", "Standard"], ["oneShot", "One-shot"], ["custom", "Separate Hold"]];
          $("[data-pick-mode]").innerHTML = (pick || seqPick) ? modes.map(([v, t]) => `<button type="button" class="chip" data-mode="${v}" aria-pressed="${pressMode === v}">${t}</button>`).join("") : "";
          const hint = $("[data-pick-hint]");
          if (pick && isOneShotCommand(pick.command)) {
            hint.textContent = pressMode === "oneShot" ? "One-shot: fires exactly once even when held. Recommended." : pressMode === "custom" ? (longPick ? "Separate Hold: tap sends the command; hold ≥600ms runs the hold action." : "Separate Hold: pick a hold action below before saving.") : "Warning: held ≥300ms double-fires this toggle. Use One-shot.";
          } else if (seqPick) {
            hint.textContent = pressMode === "custom" ? (longPick ? "Separate Hold: tap runs the sequence; hold ≥600ms runs the hold action." : "Separate Hold: pick a hold action below before saving.") : "Standard: tap runs the sequence.";
          } else if (pick) {
            hint.textContent = pressMode === "standard" ? "Standard: hold ramps volume/brightness." : pressMode === "oneShot" ? "One-shot: fires once at release." : (longPick ? "Separate Hold: tap sends the command; hold ≥600ms runs the hold action." : "Separate Hold: pick a hold action below before saving.");
          } else hint.textContent = "";
          if (holdKept && pressMode === "custom" && longPick) hint.textContent = `Its hold stays: ${longSummary(longPick)}. ${hint.textContent}`;
          const ids2 = roleIds();
          $("[data-pick-chips]").innerHTML = [
            ...devices.map((d) => {
              const member = ids2.includes(String(d.id));
              const tag = member ? "" : isHaDevice(d) ? " · HA" : " · extra";
              return `<button type="button" class="chip" data-pick-device="${escapeHtml(d.id)}" aria-pressed="${!seqList && d.id === deviceId}">${escapeHtml(d.name)}${tag}</button>`;
            }),
            `<button type="button" class="chip" data-pick-device="${SEQUENCES_CHIP}" aria-pressed="${seqList}">Run a sequence</button>`,
          ].join("");
          // The icon button: what the remote draws for this button now.
          const iconButton = $("[data-pick-icon]");
          iconButton.disabled = !pick;
          const tile = $("[data-pick-icon-tile]");
          tile.innerHTML = screenIconTile(iconId);
          const chosen = screenIcon(iconId);
          $("[data-pick-icon-name]").textContent = chosen ? `${chosen.name} (${chosen.id})` : "No icon";
          // Separate Hold needs a distinct hold command before the button can be saved.
          $('[data-sheet="done"]').disabled = !label.trim() || !(pick || seqPick || row) || (pressMode === "custom" && !longPick);
          drawLong();
        }

        /* The hold picker is built once and only its chips/list redraw, so
           typing in its search field keeps focus and its text. */
        function drawLong() {
          const longBox = $("[data-pick-long]");
          if (pressMode !== "custom" || !(pick || seqPick)) {
            longBox.style.display = "none";
            return;
          }
          longBox.style.display = "";
          if (!longBox.querySelector("[data-long-devices]")) {
            longBox.innerHTML = `<p class="wiz-hint">Hold action (fires when held ≥600ms):</p>
              ${chipRowMarkup({ attr: "data-long-devices", label: "Hold device" })}
              <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-long-search placeholder="Search hold commands" aria-label="Search hold commands" autocomplete="off" value="${escapeHtml(longQuery)}"></label>
              <div data-long-list></div>`;
            followChipRow(longBox, scroller);
          }
          const ids = roleIds();
          $("[data-long-devices]").innerHTML = [
            ...devices.map((d) => {
              const member = ids.includes(String(d.id));
              const tag = member ? "" : isHaDevice(d) ? " · HA" : " · extra";
              return `<button type="button" class="chip" data-long-device="${escapeHtml(d.id)}" aria-pressed="${d.id === longChip}">${escapeHtml(d.name)}${tag}</button>`;
            }),
            `<button type="button" class="chip" data-long-device="${ACTIVITIES_CHIP}" aria-pressed="${longChip === ACTIVITIES_CHIP}">Start an activity</button>`,
            `<button type="button" class="chip" data-long-device="${SEQUENCES_CHIP}" aria-pressed="${longChip === SEQUENCES_CHIP}">Run a sequence</button>`,
          ].join("");
          showPressedChip(longBox);
          const lsearch = $("[data-long-search]");
          if (lsearch) {
            lsearch.placeholder = longChip === ACTIVITIES_CHIP
              ? "Search activities"
              : longChip === SEQUENCES_CHIP
                ? "Search sequences"
                : "Search hold commands";
          }
          const lq = longQuery.trim().toLowerCase();
          if (longChip === ACTIVITIES_CHIP) {
            const amatches = longActivities.filter((a) => !lq || hub.activityName(a).toLowerCase().includes(lq));
            $("[data-long-list]").innerHTML = amatches.map((a) => {
              const id = String(a["Id-"]);
              const on = longPick?.kind === "activity" && longPick.activityId === id;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-long-activity="${escapeHtml(id)}"><span>${escapeHtml(hub.activityName(a))}</span></button>`;
            }).join("") || `<p class="list-note">No activities.</p>`;
          } else if (longChip === SEQUENCES_CHIP) {
            const smatches = longSequences.filter((s) => !lq || s.name.toLowerCase().includes(lq));
            $("[data-long-list]").innerHTML = smatches.map((s) => {
              const on = longPick?.kind === "sequence" && longPick.sequenceId === s.sequenceId;
              const title = s.name || `Sequence ${s.sequenceId}`;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-long-sequence="${escapeHtml(s.sequenceId)}"><span>${escapeHtml(title)}</span></button>`;
            }).join("") || `<p class="list-note">${longSequences.length ? "No matching sequences." : "No sequences in this activity yet. Create one in the Sequences tab."}</p>`;
          } else {
            const lmatches = searchDeviceCommands(devices, longChip, longQuery);
            $("[data-long-list]").innerHTML = lmatches.map(({ device, command, label: rowLabel }) => {
              const on = longPick?.kind === "command" && longPick?.deviceId === device.id && longPick?.command === command.name;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-long-chip="${escapeHtml(device.id)}" data-long-command="${escapeHtml(command.name)}"><span>${escapeHtml(rowLabel)}</span></button>`;
            }).join("") || `<p class="list-note">No commands.</p>`;
          }
        }

        function drawList() {
          const q = query.trim();
          const check = icon("check", { cls: "pick-check", label: "Current" });
          $("[data-pick-search]").placeholder = seqList ? "Search sequences" : "Search commands";
          if (seqList) {
            const lq = q.toLowerCase();
            const smatches = longSequences.filter((s) => !lq || s.name.toLowerCase().includes(lq));
            $("[data-pick-list]").innerHTML = smatches.map((s) => {
              const on = seqPick && String(seqPick.sequenceId) === String(s.sequenceId);
              const title = s.name || `Sequence ${s.sequenceId}`;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-pick-seq="${escapeHtml(s.sequenceId)}"><span>${escapeHtml(title)}</span>${on ? check : ""}</button>`;
            }).join("") || `<p class="list-note">${longSequences.length ? "No matching sequences." : "No sequences in this activity yet. Create one in the Sequences tab."}</p>`;
            drawTop();
            return;
          }
          const matches = searchDeviceCommands(devices, deviceId, q);
          const rows = matches.map(({ device, command, index, label: rowLabel }) => {
            const on = pick?.deviceId === device.id && pick?.command === command.name;
            const shot = isOneShotCommand(command) ? " · 1-shot" : "";
            return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-pick-chip="${escapeHtml(device.id)}" data-pick-command="${index}"><span>${escapeHtml(rowLabel)}${shot}</span>${on ? check : ""}</button>`;
          });
          $("[data-pick-list]").innerHTML = !devices.length
            ? `<p class="list-note">This hub has no devices with commands yet.</p>`
            : rows.length
              ? rows.join("")
              : `<p class="list-note">Nothing matches “${escapeHtml(q)}”.</p>`;
          drawTop();
        }

        function done() {
          const ok = applySoft((d) => {
            if (!row) {
              return seqPick
                ? addButton(d, { label, kind: "sequence", sequenceId: seqPick.sequenceId, name: seqPick.name, pressMode, longPress: pressMode === "custom" ? longPick : null })
                : addButton(d, { label, ...pick, functionId: iconId, pressMode, longPress: longPick });
            }
            let next = setLabel(d, row.key, label);
            if (seqPick) {
              next = setSequence(next, row.key, seqPick);
              next = pressMode === "custom" && longPick
                ? setPressMode(next, row.key, "custom", longPick)
                : setPressMode(next, row.key, "standard");
            } else if (pick) {
              next = setCommand(next, row.key, pick);
              // Re-apply the chosen press mode (setCommand auto-picks; override).
              if (pressMode === "standard") next = setPressMode(next, row.key, "standard");
              else if (pressMode === "oneShot") next = setPressMode(next, row.key, "oneShot");
              else if (pressMode === "custom" && longPick) {
                next = setPressMode(next, row.key, "custom", longPick);
              }
              // Last, so the long press carries the icon too when it runs the same command.
              next = setIcon(next, row.key, iconId);
            } else if (pressMode) {
              try {
                if (pressMode === "standard") next = setPressMode(next, row.key, "standard");
                else if (pressMode === "oneShot") next = setPressMode(next, row.key, "oneShot");
              } catch (_) {}
            }
            return next;
          });
          if (ok) close();
        }

        content.addEventListener("click", (event) => {
          if (event.target.closest("[data-pick-icon]")) {
            openIconPicker({ current: iconId, onPick: (id) => { iconId = id; drawTop(); } });
            return;
          }
          const modeBtn = event.target.closest("[data-mode]");
          if (modeBtn) {
            holdKept = false;
            pressMode = modeBtn.dataset.mode;
            if (pressMode === "oneShot" && pick) longPick = { kind: "command", deviceId: pick.deviceId, command: pick.command, functionId: pick.functionId };
            if (pressMode === "standard") longPick = null;
            if (pressMode === "custom") {
              if (longPick?.kind === "command" && pick && String(longPick.deviceId) === String(pick.deviceId) && String(longPick.command) === String(pick.command)) {
                longPick = null;
              }
              if (!longPick) longChip = deviceId;
            }
            drawTop();
            drawList();
            return;
          }
          const chip = event.target.closest("[data-pick-device]");
          if (chip) {
            if (chip.dataset.pickDevice === SEQUENCES_CHIP) {
              seqList = true;
            } else {
              deviceId = chip.dataset.pickDevice;
              seqList = false;
              seqPick = null;
              if (pressMode === "oneShot" && !pick) pressMode = "standard";
            }
            if (query) {
              query = "";
              $("[data-pick-search]").value = "";
            }
            drawTop();
            drawList();
            scrollToRow(scroller, content.querySelector(".pick-row.is-current"));
            showPressedChip(content.querySelector(".pick-top"));
            return;
          }
          const seqRow = event.target.closest("[data-pick-seq]");
          if (seqRow) {
            const seq = longSequences.find((s) => s.sequenceId === seqRow.dataset.pickSeq);
            if (seq) {
              seqPick = { kind: "sequence", sequenceId: seq.sequenceId, name: seq.name ?? "" };
              pick = null;
              seqList = true;
              if (pressMode === "oneShot") pressMode = "standard";
              drawTop();
              drawList();
            }
            return;
          }
          const lchip = event.target.closest("[data-long-device]");
          if (lchip) {
            longChip = lchip.dataset.longDevice;
            if (longQuery) {
              longQuery = "";
              const ls = $("[data-long-search]");
              if (ls) ls.value = "";
            }
            drawTop();
            return;
          }
          const lact = event.target.closest("[data-long-activity]");
          if (lact) {
            longChip = ACTIVITIES_CHIP;
            longPick = { kind: "activity", activityId: lact.dataset.longActivity };
            pressMode = "custom";
            drawTop();
            return;
          }
          const lseq = event.target.closest("[data-long-sequence]");
          if (lseq) {
            const seq = longSequences.find((s) => s.sequenceId === lseq.dataset.longSequence);
            longChip = SEQUENCES_CHIP;
            longPick = { kind: "sequence", sequenceId: lseq.dataset.longSequence, name: seq?.name ?? "" };
            pressMode = "custom";
            drawTop();
            return;
          }
          const lcmd = event.target.closest("[data-long-command]");
          if (lcmd) {
            const dev = devices.find((d) => d.id === (lcmd.dataset.longChip ?? longChip));
            const cmd = dev?.commands.find((c) => c.name === lcmd.dataset.longCommand);
            if (cmd) {
              longChip = dev.id;
              longPick = { kind: "command", deviceId: dev.id, command: cmd.name, functionId: cmd.functionId ?? 0 };
              pressMode = "custom";
              drawTop();
            }
            return;
          }
          const commandRow = event.target.closest("[data-pick-command]");
          if (commandRow) {
            const device = devices.find((d) => d.id === (commandRow.dataset.pickChip ?? deviceId));
            const command = device?.commands[Number(commandRow.dataset.pickCommand)];
            if (!command) return;
            deviceId = device.id;
            seqPick = null;
            seqList = false;
            pick = { deviceId: device.id, command: command.name, functionId: command.functionId ?? 0 };
            // A new command starts with its own icon; the owner can pick another.
            iconId = cleanFunctionId(command.functionId);
            // A hold of its own stays when the press changes (#548).
            ({ pressMode, longPress: longPick, kept: holdKept } = holdAfterPressChange({ pressMode, longPress: longPick }, pick, command));
            if (!labelTouched) {
              label = humanizeLabel(command.name).slice(0, LABEL_MAX);
              $("#touchLabel").value = label;
            }
            drawTop();
            drawList();
            return;
          }
          const act = event.target.closest("[data-sheet]")?.dataset.sheet;
          if (act === "done") done();
          else if (act === "remove" && applySoft((d) => removeButton(d, row.key))) close();
        });

        content.addEventListener("input", (event) => {
          if (event.target.id === "touchLabel") {
            label = event.target.value;
            labelTouched = true;
            drawTop();
          } else if (event.target.matches("[data-pick-search]")) {
            query = event.target.value;
            drawList();
          } else if (event.target.matches("[data-long-search]")) {
            longQuery = event.target.value;
            drawTop();
          }
        });

        content.addEventListener("keydown", (event) => {
          if (event.target.id === "touchLabel" && event.key === "Enter") {
            event.preventDefault();
            if (!$('[data-sheet="done"]').disabled) done();
          }
        });

        followChipRow(content, scroller);
        drawTop();
        drawList();
      },
    });
    sheet = opened;
    const scroller = opened.content.querySelector("[data-pick-scroll-area]");
    scrollToRow(scroller, opened.content.querySelector(".pick-row.is-current"));
    showPressedChip(opened.content.querySelector(".pick-top"));
  }

  /* `from` (a new key only): start from the other remote's setting for `buttonKey`. */
  function openHardSheet(buttonKey, { from = null } = {}) {
    sheet?.close();
    const existing = buttonKey && !from ? hardRows.find((r) => r.buttonKey === buttonKey) : null;
    const start = existing ?? from;
    const devices = pickerDevices();
    const ids = roleIds();
    const keys = hardKeysFor(remote);
    let key = (from && buttonKey) || existing?.buttonKey || keys.find((k) => !hardRows.some((r) => r.buttonKey === k)) || "VolumeUp";
    let pick = start?.action?.kind === "command" ? { ...start.action } : null;
    // A sequence press (#369): runs on tap, on any remote with hard keys.
    let seqPick = start?.action?.kind === "sequence" ? { ...start.action } : null;
    let seqList = Boolean(seqPick); // the press list shows sequences (the "Run a sequence" chip)
    let pressMode = start?.pressMode ?? (pick ? recommendedPressMode(pick.command) : "standard");
    if (seqPick && pressMode === "oneShot") pressMode = "standard";
    let longPick = start?.longPress ? { ...start.longPress } : null;
    // A key with only a hold keeps it when a press is picked (#548).
    if (!pick && !seqPick && longPick) pressMode = "custom";
    let holdKept = false; // the press changed and its own hold stayed
    const longActivities = hub.activities();
    const longSequences = sequenceChoices(seqDraft);
    let deviceId = devices.some((d) => d.id === pick?.deviceId) ? pick.deviceId : devices[0]?.id ?? "";
    let longChip = longPick?.kind === "activity"
      ? ACTIVITIES_CHIP
      : longPick?.kind === "sequence"
        ? SEQUENCES_CHIP
        : devices.some((d) => d.id === longPick?.deviceId)
          ? longPick.deviceId
          : deviceId;
    let longQuery = "";
    // Every remote when the key is alike on all of them now; this one only when it already differs.
    let all = mirrors(key);
    let allChosen = false;

    const opened = openSheet({
      label: existing ? `Hard key ${key}` : "New hard key",
      className: "pick-sheet",
      onClose: () => {
        if (sheet === opened) sheet = null;
        if (!sheet) root.querySelector(existing ? `[data-hedit="${CSS.escape(buttonKey)}"]` : '[data-act="hadd"]')?.focus();
      },
      render: (content, close) => {
        content.innerHTML = `<div class="pick-head"><h2 class="sheet-title">${existing ? "Edit hard key" : "New hard key"}</h2>
          ${existing ? `<button type="button" class="btn btn-text is-destructive" data-h="remove">Remove</button>` : ""}
          <button type="button" class="btn btn-filled btn-sm" data-h="done">Done</button></div>
          <div class="pick-scroll" data-pick-scroll-area>
            <div class="pick-meta">
              <p class="pick-now" data-h-now></p>
              <div class="m-chips" data-h-mode></div>
              <p class="wiz-hint" data-h-keep role="status"></p>
              <div data-h-twin></div>
              <p class="wiz-hint">Keys target any device — non-members are Extra (never powered). One-shot prevents hold double-toggle.</p>
              <label class="search-field">Key <select data-h-key>${keys.map((k) => `<option value="${k}"${k === key ? " selected" : ""}${hardRows.some((r) => r.buttonKey === k && k !== existing?.buttonKey) ? " disabled" : ""}>${k}</option>`).join("")}</select></label>
            </div>
            <div class="pick-top">
              ${chipRowMarkup({ attr: "data-h-devices", label: "Device" })}
              <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-h-search placeholder="Search commands" aria-label="Search commands" autocomplete="off"></label>
            </div>
            <div class="pick-list" data-h-list></div>
            <div class="pick-long" data-h-long style="display:none"></div>
          </div>`;
        const $ = (s) => content.querySelector(s);
        const scroller = $("[data-pick-scroll-area]");
        let q = "";
        function draw() {
          $("[data-h-now]").textContent = seqPick
            ? `${key}: Runs “${seqPick.name || "sequence"}”${pressMode === "custom" && longPick ? ` + Hold ${longSummary(longPick)}` : ""}`
            : pick ? `${key}: ${pick.deviceId} · ${pick.command}${pressMode === "oneShot" ? " (One-shot)" : pressMode === "custom" && longPick ? ` + Hold ${longSummary(longPick)}` : ""}`
              : longPick ? `${key}: no press · Hold ${longSummary(longPick)}. Pick the press; the hold stays.` : `${key}: not set`;
          const modes = seqPick
            ? [["standard", "Standard"], ["custom", "Custom Hold"]]
            : [["standard", "Standard"], ["oneShot", "One-shot"], ["custom", "Custom Hold"]];
          $("[data-h-keep]").textContent = holdKept && pressMode === "custom" && longPick ? `Its hold stays: ${longSummary(longPick)}. Change it under Custom Hold below.` : "";
          $("[data-h-mode]").innerHTML = (pick || seqPick) ? modes.map(([v, t]) => `<button type="button" class="chip" data-h-modebtn="${v}" aria-pressed="${pressMode === v}">${t}</button>`).join("") : "";
          $("[data-h-devices]").innerHTML = [
            ...devices.map((d) => `<button type="button" class="chip" data-h-dev="${escapeHtml(d.id)}" aria-pressed="${!seqList && d.id === deviceId}">${escapeHtml(d.name)}${ids.includes(String(d.id)) ? "" : " · extra"}</button>`),
            `<button type="button" class="chip" data-h-dev="${SEQUENCES_CHIP}" aria-pressed="${seqList}">Run a sequence</button>`,
          ].join("");
          const hsearch = $("[data-h-search]");
          if (hsearch) hsearch.placeholder = seqList ? "Search sequences" : "Search commands";
          if (seqList) {
            const lq = q.trim().toLowerCase();
            const check = icon("check", { cls: "pick-check", label: "Current" });
            const smatches = longSequences.filter((s) => !lq || s.name.toLowerCase().includes(lq));
            $("[data-h-list]").innerHTML = smatches.map((s) => {
              const on = seqPick && String(seqPick.sequenceId) === String(s.sequenceId);
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-h-seq="${escapeHtml(s.sequenceId)}"><span>${escapeHtml(s.name || `Sequence ${s.sequenceId}`)}</span>${on ? check : ""}</button>`;
            }).join("") || `<p class="list-note">${longSequences.length ? "No matching sequences." : "No sequences in this activity yet. Create one in the Sequences tab."}</p>`;
          } else {
            const matches = searchDeviceCommands(devices, deviceId, q);
            $("[data-h-list]").innerHTML = matches.map(({ device, command, label: rowLabel }) => {
              const on = pick?.deviceId === device.id && pick?.command === command.name;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-h-chip="${escapeHtml(device.id)}" data-h-cmd="${escapeHtml(command.name)}"><span>${escapeHtml(rowLabel)}${isOneShotCommand(command.name) ? " · 1-shot" : ""}</span></button>`;
            }).join("") || `<p class="list-note">No commands.</p>`;
          }
          // Custom Hold needs a distinct hold action before the key can be saved.
          $('[data-h="done"]').disabled = !(pick || seqPick) || (pressMode === "custom" && !longPick);
          drawLong();
          $("[data-h-twin]").innerHTML = twinMarkup();
        }
        /* The hold picker is built once and only its chips/list redraw, so
           typing in its search field keeps focus and its text. */
        function drawLong() {
          const longBox = $("[data-h-long]");
          if (pressMode !== "custom" || !(pick || seqPick)) {
            longBox.style.display = "none";
            return;
          }
          longBox.style.display = "";
          if (!longBox.querySelector("[data-h-long-devices]")) {
            longBox.innerHTML = `<p class="wiz-hint">Hold action (fires when held ≥600ms):</p>
              <button type="button" class="btn btn-text btn-sm" data-h-clear-hold>Remove hold</button>
              ${chipRowMarkup({ attr: "data-h-long-devices", label: "Hold device" })}
              <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-h-long-search placeholder="Search hold commands" aria-label="Search hold commands" autocomplete="off" value="${escapeHtml(longQuery)}"></label>
              <div data-h-long-list></div>`;
            followChipRow(longBox, scroller);
          }
          $("[data-h-clear-hold]").style.display = holdAfterModeChange({ longPress: longPick }, "standard", pick ?? seqPick).kept ? "" : "none";
          $("[data-h-long-devices]").innerHTML = [
            ...devices.map((d) => {
              const member = ids.includes(String(d.id));
              const tag = member ? "" : isHaDevice(d) ? " · HA" : " · extra";
              return `<button type="button" class="chip" data-h-long-device="${escapeHtml(d.id)}" aria-pressed="${d.id === longChip}">${escapeHtml(d.name)}${tag}</button>`;
            }),
            `<button type="button" class="chip" data-h-long-device="${ACTIVITIES_CHIP}" aria-pressed="${longChip === ACTIVITIES_CHIP}">Start an activity</button>`,
            `<button type="button" class="chip" data-h-long-device="${SEQUENCES_CHIP}" aria-pressed="${longChip === SEQUENCES_CHIP}">Run a sequence</button>`,
          ].join("");
          showPressedChip(longBox);
          const lsearch = $("[data-h-long-search]");
          if (lsearch) {
            lsearch.placeholder = longChip === ACTIVITIES_CHIP
              ? "Search activities"
              : longChip === SEQUENCES_CHIP
                ? "Search sequences"
                : "Search hold commands";
          }
          const lq = longQuery.trim().toLowerCase();
          if (longChip === ACTIVITIES_CHIP) {
            const amatches = longActivities.filter((a) => !lq || hub.activityName(a).toLowerCase().includes(lq));
            $("[data-h-long-list]").innerHTML = amatches.map((a) => {
              const id = String(a["Id-"]);
              const on = longPick?.kind === "activity" && longPick.activityId === id;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-h-long-activity="${escapeHtml(id)}"><span>${escapeHtml(hub.activityName(a))}</span></button>`;
            }).join("") || `<p class="list-note">No activities.</p>`;
          } else if (longChip === SEQUENCES_CHIP) {
            const smatches = longSequences.filter((s) => !lq || s.name.toLowerCase().includes(lq));
            $("[data-h-long-list]").innerHTML = smatches.map((s) => {
              const on = longPick?.kind === "sequence" && longPick.sequenceId === s.sequenceId;
              const title = s.name || `Sequence ${s.sequenceId}`;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-h-long-sequence="${escapeHtml(s.sequenceId)}"><span>${escapeHtml(title)}</span></button>`;
            }).join("") || `<p class="list-note">${longSequences.length ? "No matching sequences." : "No sequences in this activity yet. Create one in the Sequences tab."}</p>`;
          } else {
            const lmatches = searchDeviceCommands(devices, longChip, longQuery);
            $("[data-h-long-list]").innerHTML = lmatches.map(({ device, command, label: rowLabel }) => {
              const on = longPick?.kind === "command" && longPick?.deviceId === device.id && longPick?.command === command.name;
              return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-h-long-chip="${escapeHtml(device.id)}" data-h-long-command="${escapeHtml(command.name)}"><span>${escapeHtml(rowLabel)}</span></button>`;
            }).join("") || `<p class="list-note">No commands.</p>`;
          }
        }
        function twinMarkup() {
          const shown = shownTwins();
          if (!shown.length) return "";
          const having = shown.filter((t) => twinHas(t, key));
          if (!having.length) {
            return `<p class="wiz-hint">${shown.length > 1 ? "The other remotes have" : "The other remote has"} no ${escapeHtml(key)} key, so this one is this remote's alone.</p>`;
          }
          const mine = (pick || seqPick) ? { action: seqPick ?? pick, pressMode, longPress: longPick, doublePress: start?.doublePress ?? null } : null;
          const lines = having.map((t) => {
            const theirs = twinRow(t, key);
            const now = theirs
              ? `On ${twinName(t)}: ${theirs.action?.kind === "command" || theirs.action?.kind === "sequence" ? actionSummary(theirs.action) + pressModeSummary(theirs) : "something else"}`
              : `Not set on ${twinName(t)}`;
            const use = !sameKey(mine, theirs) && (theirs?.action?.kind === "command" || theirs?.action?.kind === "sequence")
              ? ` <button type="button" class="btn btn-text btn-sm" data-h-theirs="${escapeHtml(t.remote)}">Use it here</button>`
              : "";
            return `<p class="wiz-hint">${escapeHtml(now)}.${use}</p>`;
          }).join("");
          const scope = [["all", having.length > 1 ? "All remotes" : "Both remotes"], ["this", "Only this remote"]]
            .map(([v, t]) => `<button type="button" class="chip" data-h-scope="${v}" aria-pressed="${(v === "all") === all}">${escapeHtml(t)}</button>`).join("");
          return `<div class="m-chips" role="group" aria-label="Which remotes">${scope}</div>${lines}`;
        }
        content.addEventListener("click", (ev) => {
          if (ev.target.closest("[data-h-clear-hold]")) {
            pressMode = "standard";
            longPick = null;
            holdKept = false;
            draw();
            return;
          }
          const mb = ev.target.closest("[data-h-modebtn]");
          if (mb) {
            ({ pressMode, longPress: longPick, kept: holdKept } = holdAfterModeChange({ pressMode, longPress: longPick }, mb.dataset.hModebtn, pick));
            if (pressMode === "custom" && !longPick) longChip = deviceId;
            draw();
            return;
          }
          const dc = ev.target.closest("[data-h-dev]");
          if (dc) {
            if (dc.dataset.hDev === SEQUENCES_CHIP) {
              seqList = true;
            } else {
              deviceId = dc.dataset.hDev;
              seqList = false;
              seqPick = null;
              if (pressMode === "oneShot" && !pick) pressMode = "standard";
            }
            if (q) {
              q = "";
              $("[data-h-search]").value = "";
            }
            draw();
            showPressedChip(content.querySelector(".pick-top"));
            return;
          }
          const seqRow = ev.target.closest("[data-h-seq]");
          if (seqRow) {
            const seq = longSequences.find((s) => s.sequenceId === seqRow.dataset.hSeq);
            if (seq) {
              seqPick = { kind: "sequence", sequenceId: seq.sequenceId, name: seq.name ?? "" };
              pick = null;
              seqList = true;
              if (pressMode === "oneShot") pressMode = "standard";
              draw();
            }
            return;
          }
          const ldc = ev.target.closest("[data-h-long-device]");
          if (ldc) {
            longChip = ldc.dataset.hLongDevice;
            if (longQuery) {
              longQuery = "";
              const ls = $("[data-h-long-search]");
              if (ls) ls.value = "";
            }
            draw();
            return;
          }
          const lact = ev.target.closest("[data-h-long-activity]");
          if (lact) {
            longChip = ACTIVITIES_CHIP;
            longPick = { kind: "activity", activityId: lact.dataset.hLongActivity };
            pressMode = "custom";
            draw();
            return;
          }
          const lseq = ev.target.closest("[data-h-long-sequence]");
          if (lseq) {
            const seq = longSequences.find((s) => s.sequenceId === lseq.dataset.hLongSequence);
            longChip = SEQUENCES_CHIP;
            longPick = { kind: "sequence", sequenceId: lseq.dataset.hLongSequence, name: seq?.name ?? "" };
            pressMode = "custom";
            draw();
            return;
          }
          const lcmd = ev.target.closest("[data-h-long-command]");
          if (lcmd) {
            const ldev = devices.find((d) => d.id === (lcmd.dataset.hLongChip ?? longChip));
            const c = ldev?.commands.find((x) => x.name === lcmd.dataset.hLongCommand);
            if (c) {
              longChip = ldev.id;
              longPick = { kind: "command", deviceId: ldev.id, command: c.name, functionId: c.functionId ?? 0 };
              pressMode = "custom";
              draw();
            }
            return;
          }
          const sc = ev.target.closest("[data-h-scope]");
          if (sc) { all = sc.dataset.hScope === "all"; allChosen = true; draw(); return; }
          const use = ev.target.closest("[data-h-theirs]");
          if (use) {
            const theirs = twinRow(twins.find((t) => t.remote === use.dataset.hTheirs), key);
            if (theirs?.action?.kind === "command" || theirs?.action?.kind === "sequence") {
              if (theirs.action.kind === "sequence") {
                seqPick = { ...theirs.action };
                pick = null;
                seqList = true;
              } else {
                pick = { ...theirs.action };
                seqPick = null;
                seqList = false;
              }
              pressMode = theirs.pressMode ?? "standard";
              if (seqPick && pressMode === "oneShot") pressMode = "standard";
              longPick = theirs.longPress ? { ...theirs.longPress } : null;
              if (pick && devices.some((d) => d.id === pick.deviceId)) deviceId = pick.deviceId;
              if (longPick?.kind === "activity") longChip = ACTIVITIES_CHIP;
              else if (longPick?.kind === "sequence") longChip = SEQUENCES_CHIP;
              else if (devices.some((d) => d.id === longPick?.deviceId)) longChip = longPick.deviceId;
            }
            draw();
            showPressedChip(content.querySelector(".pick-top"));
            return;
          }
          const cmd = ev.target.closest("[data-h-cmd]");
          if (cmd) {
            const dev = devices.find((d) => d.id === (cmd.dataset.hChip ?? deviceId));
            const c = dev?.commands.find((x) => x.name === cmd.dataset.hCmd);
            if (c) {
              deviceId = dev.id;
              seqPick = null;
              seqList = false;
              pick = { kind: "command", deviceId: dev.id, command: c.name, functionId: c.functionId ?? 0 };
              // A hold of its own stays when the press changes (#548).
              ({ pressMode, longPress: longPick, kept: holdKept } = holdAfterPressChange({ pressMode, longPress: longPick }, pick, c));
              draw();
            }
            return;
          }
          const act = ev.target.closest("[data-h]")?.dataset.h;
          if (act === "done" && (pick || seqPick)) {
            const action = seqPick ?? pick;
            const row = { key, buttonKey: key, buttonId: existing?.buttonId ?? null, action, pressMode, longPress: longPick, doublePress: start?.doublePress ?? null, doubleDesc: start?.doubleDesc ?? null, holdOther: false, extra: action.kind === "command" ? !ids.includes(String(action.deviceId)) : false, locked: false };
            // A renamed key leaves the other remotes' old key only if they were alike.
            if (existing && key !== buttonKey) applyToTwins(buttonKey, existing, null, all && mirrors(buttonKey));
            applyToTwins(key, hardRows.find((r) => r.buttonKey === key) ?? null, row, all);
            if (existing) {
              hardRows = hardRows.map((r) => r.buttonKey === buttonKey ? { ...row, buttonId: r.buttonId } : r);
              // Key rename: if key changed, replace.
              if (key !== buttonKey) {
                hardRows = hardRows.filter((r) => r.buttonKey !== buttonKey);
                if (!hardRows.some((r) => r.buttonKey === key)) hardRows.push(row);
              }
            } else {
              hardRows.push(row);
              hardRows.sort((a, b) => a.buttonKey.localeCompare(b.buttonKey));
            }
            markDirty();
            close();
          } else if (act === "remove") {
            removeKey(buttonKey, all);
            close();
          }
        });
        content.addEventListener("input", (ev) => {
          if (ev.target.matches("[data-h-search]")) { q = ev.target.value; draw(); }
          else if (ev.target.matches("[data-h-long-search]")) { longQuery = ev.target.value; drawLong(); }
        });
        content.addEventListener("change", (ev) => {
          if (ev.target.matches("[data-h-key]")) {
            key = ev.target.value;
            if (!allChosen) all = mirrors(key);
            draw();
          }
        });
        followChipRow(content, scroller);
        draw();
      },
    });
    sheet = opened;
    showPressedChip(opened.content.querySelector(".pick-top"));
  }

  function openGestureSheet(gestureKey) {
    sheet?.close();
    const existing = gestureKey ? gestureRows.find((r) => r.gestureKey === gestureKey) : null;
    const devices = pickerDevices();
    let gkey = existing?.gestureKey ?? GESTURE_KEYS.find((k) => !gestureRows.some((r) => r.gestureKey === k)) ?? "Tap";
    let pick = existing?.action?.kind === "command" ? { ...existing.action } : null;
    let longPick = existing?.longPress ? { ...existing.longPress } : null;
    let doublePick = existing?.doublePress ?? null;
    let deviceId = devices.some((d) => d.id === pick?.deviceId) ? pick.deviceId : devices[0]?.id ?? "";

    const opened = openSheet({
      label: existing ? `Gesture ${gkey}` : "New gesture",
      className: "pick-sheet",
      onClose: () => {
        if (sheet === opened) sheet = null;
      },
      render: (content, close) => {
        content.innerHTML = `<div class="pick-head"><h2 class="sheet-title">${existing ? "Edit gesture" : "New gesture"}</h2>
          ${existing ? `<button type="button" class="btn btn-text is-destructive" data-g="remove">Remove</button>` : ""}
          <button type="button" class="btn btn-filled btn-sm" data-g="done">Done</button></div>
          <div class="pick-scroll" data-pick-scroll-area>
            <div class="pick-meta">
              <p class="pick-now" data-g-now></p>
              <p class="wiz-hint">Gestures cannot use hub one-shot: avoid raw toggles on Tap, or enable HA-side debounce. Prefer On/Off or Up/Down. Hold-swipes ramp.</p>
              <label>Gesture <select data-g-key>${GESTURE_KEYS.map((k) => `<option value="${k}"${k === gkey ? " selected" : ""}${gestureRows.some((r) => r.gestureKey === k && k !== existing?.gestureKey) ? " disabled" : ""}>${k}</option>`).join("")}</select></label>
            </div>
            <div class="pick-top">
              ${chipRowMarkup({ attr: "data-g-devices", label: "Device" })}
              <label class="search-field">${icon("search", { size: 22 })}<input type="search" data-g-search placeholder="Search commands"></label>
            </div>
            <div class="pick-list" data-g-list></div>
            <div data-g-warn></div>
          </div>`;
        const $ = (s) => content.querySelector(s);
        const scroller = $("[data-pick-scroll-area]");
        let q = "";
        function draw() {
          $("[data-g-now]").textContent = pick ? `${gkey}: ${pick.deviceId} · ${pick.command}` : `${gkey}: not set`;
          $("[data-g-devices]").innerHTML = devices.map((d) => `<button type="button" class="chip" data-g-dev="${escapeHtml(d.id)}" aria-pressed="${d.id === deviceId}">${escapeHtml(d.name)}</button>`).join("");
          const matches = searchDeviceCommands(devices, deviceId, q);
          $("[data-g-list]").innerHTML = matches.map(({ device, command, label: rowLabel }) => {
            const on = pick?.deviceId === device.id && pick?.command === command.name;
            return `<button type="button" class="pick-row${on ? " is-current" : ""}" data-g-chip="${escapeHtml(device.id)}" data-g-cmd="${escapeHtml(command.name)}"><span>${escapeHtml(rowLabel)}${isOneShotCommand(command.name) ? " ⚠ toggle" : ""}</span></button>`;
          }).join("") || `<p class="list-note">No commands.</p>`;
          $('[data-g="done"]').disabled = !pick;
          // Live simulation against draft.
          try {
            const tmpGestures = [...gestureRows.filter((r) => r.gestureKey !== gkey), { gestureKey: gkey, buttonId: existing?.buttonId ?? 1, action: pick ?? { kind: "command", deviceId, command: "X", functionId: 0 }, longPress: longPick, doublePress: doublePick }];
            const tmpMap = buildTouchControlsMapList(hub.state.config, { soft: softDraft, hard: { rows: hardRows }, gestures: { rows: tmpGestures }, sequences: seqDraft });
            const sim = gestureSimulation({ mapList: tmpMap, activityList: hub.state.config.activityList }, activityId, gkey);
            $("[data-g-warn]").innerHTML = sim.ok
              ? `<p class="wiz-hint">✓ Resolves to ${sim.resolved} on device ${sim.deviceId}.${sim.warnings?.length ? " " + escapeHtml(sim.warnings[0]) : ""}</p>`
              : `<p class="wiz-hint" style="color:var(--warning)">⚠ ${escapeHtml(sim.warnings?.[0] ?? sim.reason)}</p>`;
          } catch (e) {
            $("[data-g-warn]").innerHTML = "";
          }
        }
        content.addEventListener("click", (ev) => {
          const dc = ev.target.closest("[data-g-dev]");
          if (dc) {
            deviceId = dc.dataset.gDev;
            if (q) {
              q = "";
              $("[data-g-search]").value = "";
            }
            draw();
            showPressedChip(content.querySelector(".pick-top"));
            return;
          }
          const cmd = ev.target.closest("[data-g-cmd]");
          if (cmd) {
            const dev = devices.find((d) => d.id === (cmd.dataset.gChip ?? deviceId));
            const c = dev?.commands.find((x) => x.name === cmd.dataset.gCmd);
            if (c) {
              deviceId = dev.id;
              pick = { kind: "command", deviceId: dev.id, command: c.name, functionId: c.functionId ?? 0 };
              draw();
            }
            return;
          }
          const act = ev.target.closest("[data-g]")?.dataset.g;
          if (act === "done" && pick) {
            const row = { gestureKey: gkey, buttonId: existing?.buttonId ?? null, action: pick, longPress: longPick, doublePress: doublePick, rawLong: longPick ? { "DeviceId-": Number(longPick.deviceId), __type: "ButtonCommandAction", "FunctionId-": Number(longPick.functionId) || 0, CommandName: longPick.command } : null, rawDouble: doublePick };
            if (existing) {
              gestureRows = gestureRows.map((r) => r.gestureKey === gestureKey ? (gkey !== gestureKey ? { ...row } : { ...row, gestureKey: gkey }) : r);
              if (gkey !== gestureKey) gestureRows = gestureRows.filter((r, i, arr) => arr.findIndex((x) => x.gestureKey === r.gestureKey) === i);
            } else gestureRows.push(row);
            markDirty();
            close();
          } else if (act === "remove") {
            gestureRows = gestureRows.filter((r) => r.gestureKey !== gestureKey);
            markDirty();
            close();
          }
        });
        content.addEventListener("input", (ev) => {
          if (ev.target.matches("[data-g-search]")) { q = ev.target.value; draw(); }
        });
        content.addEventListener("change", (ev) => {
          if (ev.target.matches("[data-g-key]")) { gkey = ev.target.value; draw(); }
        });
        followChipRow(content, scroller);
        draw();
      },
    });
    sheet = opened;
    showPressedChip(opened.content.querySelector(".pick-top"));
  }

  async function save() {
    if (saving || !dirty) return;
    let initialPayload;
    try {
      initialPayload = currentPayload();
    } catch (error) {
      snackbar(`Not saved — ${error.message}`, { error: true });
      return;
    }
    const base = isSmart() ? hardBase : softDraft.base;
    const twinChecks = twinsChanged().map((t) => ({ remote: t.remote, base: t.base }));
    savedTouch = touchChanged();
    saving = true;
    render();
    const reread = () => {
      softDraft = readTouchScreen(hub.state.config, activityId);
      readKeys();
      gestureRows = readGestures(hub.state.config, activityId).rows;
      seqDraft = readActivitySequenceDraft(hub.state.config, activityId, { remote });
    };
    try {
      await saveTouchWithRebase({
        getConfig: () => hub.state.config,
        reloadConfig: () => hub.reloadConfig(),
        buildPayload: (cfg) => (cfg === hub.state.config && initialPayload && cfg.revision === initialPayload.baseRevision
          ? initialPayload
          : currentPayload(cfg)),
        activityId,
        base,
        remote,
        twins: twinChecks,
        saveFn: (p) => api.saveActivity(p),
      });
      dirty = false;
      saved = true;
      await hub.reloadConfig();
      reread();
      snackbar(`Saved. ${syncNote()}`);
    } catch (error) {
      // The hub can apply a save and still report a failure (a slow engine),
      // so look at what it has now before saying what happened.
      if (!error.reloaded) await hub.reloadConfig();
      const sentMapList = error.lastPayload?.mapList ?? initialPayload.mapList;
      const outcome = hub.state.configError
        ? "unknown"
        : controlsSaveOutcome(hub.state.config, activityId, base, sentMapList, { remote, twins: twinChecks });
      if (error.status === 504 && outcome !== "saved") {
        // The hub's writer hasn't answered yet and may still apply this save.
        snackbar("The hub is still saving. Your changes are still here; reload in a minute to see whether they landed before you save again.", { error: true });
      } else if (outcome === "saved") {
        dirty = false;
        saved = true;
        reread();
        snackbar(`Saved, though the hub was slow to confirm. ${syncNote()}`);
      } else if (outcome === "unchanged") {
        snackbar(`Not saved — ${error.message || "hub error"}. Nothing changed on the hub; your changes are still here, so you can try again.`, { error: true });
      } else if (outcome === "changed") {
        dirty = false;
        saved = true;
        reread();
        snackbar("The hub didn't confirm the save, and its copy of this screen changed. This shows what the hub has now.", { error: true });
      } else {
        snackbar(`Couldn't save — ${error.message || "hub error"}. Reload to see what the hub has.`, { error: true });
      }
    } finally {
      saving = false;
      if (!section.hidden) render();
    }
  }

  function undo() {
    softDraft = readTouchScreen(hub.state.config, activityId);
    readKeys();
    gestureRows = readGestures(hub.state.config, activityId).rows;
    seqDraft = readActivitySequenceDraft(hub.state.config, activityId, { remote });
    dirty = false;
    render();
  }

  async function confirmDiscard() {
    if (saving) {
      snackbar("Saving to the hub… one moment");
      return false;
    }
    if (!dirty) return true;
    const discard = await confirmDialog({
      title: "Discard changes?",
      text: "Nothing has been saved to the hub yet.",
      confirmLabel: "Discard",
      destructive: true,
    });
    if (discard) dirty = false;
    return discard;
  }

  async function requestClose() {
    if (await confirmDiscard()) location.hash = fromRemotes ? "#remotes" : "#activities";
  }

  root.addEventListener("click", (event) => {
    if (saving) return;
    const tab = event.target.closest("[data-tab]");
    if (tab) {
      activeTab = tab.dataset.tab;
      render();
      return;
    }
    const edit = event.target.closest("[data-edit]");
    if (edit) {
      openSoftButtonSheet(edit.dataset.edit);
      return;
    }
    const move = event.target.closest("[data-move]");
    if (move) {
      applySoft((d) => moveButton(d, move.dataset.move, Number(move.dataset.step)));
      return;
    }
    const hedit = event.target.closest("[data-hedit]");
    if (hedit) {
      openHardSheet(hedit.dataset.hedit);
      return;
    }
    const hremove = event.target.closest("[data-hremove]");
    if (hremove) {
      // A key alike on both goes from both; one set for this remote only goes from this one.
      removeKey(hremove.dataset.hremove, mirrors(hremove.dataset.hremove));
      return;
    }
    const htwin = event.target.closest("[data-htwin]");
    if (htwin) {
      openHardSheet(htwin.dataset.htwin, { from: twinOnlyRows().find((r) => r.key === htwin.dataset.htwin)?.row ?? null });
      return;
    }
    const sedit = event.target.closest("[data-sedit]");
    if (sedit) {
      openSequenceSheet(sedit.dataset.sedit);
      return;
    }
    const gedit = event.target.closest("[data-gedit]");
    if (gedit) {
      openGestureSheet(gedit.dataset.gedit);
      return;
    }
    const gremove = event.target.closest("[data-gremove]");
    if (gremove) {
      gestureRows = gestureRows.filter((r) => r.gestureKey !== gremove.dataset.gremove);
      markDirty();
      return;
    }
    const gfix = event.target.closest("[data-gfix]");
    if (gfix) {
      const gkey = gfix.dataset.gfix;
      const sim = simulateAgainstDraft(gkey);
      if (sim.reason === "hard-gate-blocked" && sim.hardKey && sim.deviceId && sim.command) {
        // One-click fix: add the missing hard key to this activity.
        if (!hardRows.some((r) => r.buttonKey === sim.hardKey)) {
          const all = mirrors(sim.hardKey);
          hardRows.push({
            buttonKey: sim.hardKey,
            buttonId: null,
            action: { kind: "command", deviceId: sim.deviceId, command: sim.command, functionId: sim.functionId ?? 0 },
            pressMode: "standard",
            longPress: null,
            doublePress: null,
            extra: !roleIds().includes(String(sim.deviceId)),
            locked: false,
          });
          applyToTwins(sim.hardKey, null, hardRows.at(-1), all);
          markDirty();
          snackbar(`Added hard key ${sim.hardKey} so ${gkey} can resolve. Save to apply.`);
        }
      }
      return;
    }
    const act = event.target.closest("[data-act]")?.dataset.act;
    if (act === "add") openSoftButtonSheet(null);
    else if (act === "hadd") openHardSheet(null);
    else if (act === "sadd") openSequenceSheet(null);
    else if (act === "htake") {
      for (const { row, key } of twinOnlyRows()) {
        if (row.action?.kind !== "command" && row.action?.kind !== "sequence") continue;
        hardRows.push({ ...structuredClone(row), key, buttonKey: key, buttonId: null });
      }
      hardRows.sort((a, b) => a.buttonKey.localeCompare(b.buttonKey));
      markDirty();
    }
    else if (act === "gadd") openGestureSheet(null);
    else if (act === "save") save();
    else if (act === "undo") undo();
    else if (act === "retry") hub.reloadConfig().then(() => view.onShow({ args: [activityId] }));
  });

  window.addEventListener("beforeunload", (event) => {
    if (!dirty || section.hidden) return;
    event.preventDefault();
    event.returnValue = "";
  });

  const view = {
    async onShow({ args = [] } = {}) {
      const token = (showToken += 1);
      sheet?.close();
      softDraft = null;
      hardRows = [];
      gestureRows = [];
      seqDraft = null;
      dirty = false;
      saving = false;
      saved = false;
      blocked = "";
      try {
        activityId = decodeURIComponent(args[0] ?? "");
      } catch (_) {
        activityId = "";
      }
      fromRemotes = isKeyRemote(args[1]);
      remote = fromRemotes ? String(args[1]) : TOUCH_REMOTE;
      activeTab = isSmart() ? "hard" : "soft";
      hardBase = "";
      twins = [];
      paired = undefined;
      root.innerHTML = `<div class="m-center">${spinner("Loading")}</div>`;
      updateBar();
      await hub.ensureFreshConfig();
      if (token !== showToken || section.hidden) return;
      if (hub.state.configError) {
        renderBlocked("error");
        return;
      }
      if (!hub.activityById(activityId)) {
        renderBlocked("missing");
        return;
      }
      softDraft = readTouchScreen(hub.state.config, activityId);
      try {
        readKeys();
      } catch (_) { hardRows = []; }
      try {
        gestureRows = readGestures(hub.state.config, activityId).rows;
      } catch (_) { gestureRows = []; }
      seqDraft = readActivitySequenceDraft(hub.state.config, activityId, { remote });
      baseMapText = JSON.stringify(hub.state.config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `${remote}Activity${activityId}`));
      render();
      loadPaired(token);
      root.querySelector(".wiz-intro h2")?.focus({ preventScroll: true });
    },
    onHide() {
      showToken += 1;
      sheet?.close();
    },
    confirmLeave: confirmDiscard,
  };
  return view;
}
