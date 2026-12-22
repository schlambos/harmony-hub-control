/* Remotes (#remotes, under Settings): the remotes paired with the hub, a
   pairing window for one more, then a section for each paired remote, all
   built the same way: rows that open a page. Every remote with keys gets
   "Buttons for each activity", one row per activity opening the same editor
   (#touch/<id>/<EquadID>); a remote without a screen also gets its activity
   buttons (#activitybuttons/<EquadID>), and the Companion its home control
   buttons (#homebuttons, #homebuttons/<id>); so does a Harmony Elite or 950
   (#homebuttons/screen, #homebuttons/screen/<id>). The remote with a screen
   also gets its Background: a picture framed here and saved on the hub
   (remote-background-model.js). Each remote has its own maps,
   named by its EquadID. Their keys stay alike (the editor changes every remote
   unless a key is set for one remote only), so each activity row only says
   where they differ. Models in remotes-model.js.

   A remote without a screen needs a map of its own for every activity, or
   it does nothing while that activity runs. Pairing one adds the maps it
   lacks, and a remote found without them gets a notice with one button that
   adds them (issue #86).

   Pairing never touches a remote of another kind: stock hal keeps one remote
   per kind and replaces only an older one of the same kind. With multi-remote
   on (the hub says `multiRemote`) only a remote with a screen or a keyboard
   does that; a second remote without a screen of the same model joins the
   first, and the two share that model's maps, so the page shows one section
   per model. The
   page reads the slot table before and after the window and says exactly
   what changed. Each slot can be unpaired.

   Remote setup diagnostics (a collapsible card under the pairing window) check
   the hub's saved setup and watch what a remote with a screen asks for during
   a 5-minute capture, then say in plain English where setup stops (#422, #380,
   #278). Its logic is remote-diagnostics.js; the file people attach to an
   issue is built in remotes-model.js. */

import * as api from "../api.js";
import * as hub from "../state.js";
import { confirmDialog, escapeHtml, iconTile, listRow, sectionLabel, snackbar, spinner } from "../ui/shell.js";
import {
  ACTIVITY_BUTTONS,
  CRADLE_SEQUENCE,
  DIAGNOSTICS_STEPS,
  PAIRING_STEPS,
  RF_SLOTS,
  SCREEN_PROVISIONING_STEPS,
  SCREEN_SKIN_IDS,
  SEND_HUB_ACCOUNT_CONFIRM,
  SMART_CONTROL_EQUAD,
  buildRemoteActivityMapsMapList,
  diagnosticsCaptureStatus,
  diagnosticsChecks,
  diagnosticsDoctorLog,
  diagnosticsScreenRemotes,
  diagnosticsVerdict,
  firstSyncGuidance,
  keyComparison,
  missingRemoteActivityMaps,
  pairOutcome,
  pairedMessage,
  parseRfInfo,
  readActivityButtons,
  remoteActivityMapsSaveOutcome,
  remoteKindName,
  remoteModels,
} from "./remotes-model.js";
import {
  SCREEN,
  THUMBNAIL,
  backgroundPicture,
  cropRect,
  dragPan,
  pictureTooLargeMessage,
  pictureUrl,
  readBackground,
  savedMessage,
  uploadRequest,
} from "./remote-background-model.js";
import { saveMapList } from "./map-save.js";
import { createDiagnosticsController, REPAIR_POLL_MS } from "./remote-diagnostics.js";
import { hasRemoteMaps } from "./touch-model.js";
import { COMPANION_EQUAD, SCREEN_EQUAD, hasHomeButtons, homeRemote, screenVariantSkin } from "./home-buttons-model.js";

const SMART_CONTROL_STEPS = `On a Harmony Smart Control, ${PAIRING_STEPS[SMART_CONTROL_EQUAD]}.`;

/* Pairing steps per family, for the pair card: every kind the hub accepts
   with steps proven somewhere (hardware, or the remote's own UI code). */
const PAIR_STEPS_SENTENCE = `On a Harmony Smart Control or a remote with a screen (Touch, Ultimate, Ultimate One, Ultimate Home, Elite, 950), ${PAIRING_STEPS[SMART_CONTROL_EQUAD]}.`;

/* What a screen remote needs after pairing, numbered. Kept next to the
   pairing window because that is where people are when the remote stays on
   the myharmony.com screen (#278, #296, HA#33). */
/* The cradle order, open (not behind a summary): users only learned it on
   Reddit (#422, #402). Shown while the window is open and after a screen
   remote pairs. */
function cradleSequenceCard() {
  return `<div class="remotes-provisioning" data-cradle-sequence>
      <p class="remotes-diag-lead">A remote with a screen (Touch, Ultimate, Elite, 950): do this in order</p>
      <ol class="m-list-note">${CRADLE_SEQUENCE.map((s) => `<li>${escapeHtml(s)}</li>`).join("")}</ol>
    </div>`;
}

function screenProvisioningCard() {
  return `${cradleSequenceCard()}<details class="remotes-provisioning">
      <summary>If it still doesn't sync</summary>
      <ol class="m-list-note">${SCREEN_PROVISIONING_STEPS.slice(2).map((s) => `<li>${escapeHtml(s)}</li>`).join("")}</ol>
    </details>`;
}

/* The hub allows up to 120 s, but the request lasts the whole window plus
   hal's clean-up, and the macOS app gives up on a request after 120 s. */
const WINDOWS = [30, 60];
const DEFAULT_WINDOW = 60;

export function sendHubAccountConfirmation(remote) {
  const name = remote?.name || remote?.short || "Screen remote";
  return `${name} (slot ${Number(remote?.slot)}). ${SEND_HUB_ACCOUNT_CONFIRM}`;
}

export function diagnosticsAccountCard(snapshot, state, selectedSlot) {
  const remotes = diagnosticsScreenRemotes(snapshot);
  if (!remotes.length) return "";
  const selected = remotes.some((r) => r.slot === Number(selectedSlot)) ? Number(selectedSlot) : remotes[0].slot;
  const working = Boolean(state?.busy) && state.busy !== "loading";
  const disabled = working ? " disabled" : "";
  const result = state?.accountResult;
  const chooser = remotes.length > 1
    ? `<label class="remotes-window">Remote <select data-diag="account-slot" data-diag-account-slot${disabled}>${remotes.map((r) =>
        `<option value="${r.slot}"${r.slot === selected ? " selected" : ""}>${escapeHtml(r.name)} (slot ${r.slot})</option>`).join("")}</select></label>`
    : `<p class="list-note">${escapeHtml(remotes[0].name)} (slot ${remotes[0].slot})</p>`;
  return `<div class="remotes-diag-account" data-diag-account>
      <p class="list-note">Send the hub's live account to one paired screen remote. No cradle is needed.</p>
      ${chooser}
      <div class="actions"><button type="button" class="btn btn-filled" data-diag="send-account" data-slot="${selected}"${disabled}>${state?.busy === "sending-account" ? "Sending hub account…" : "Send hub account to remote"}</button></div>
      ${result ? `<div class="notice ${result.ok ? "notice-ok" : "notice-error"}" role="${result.ok ? "status" : "alert"}" data-diag-account-result="${result.ok ? "ok" : "error"}">${escapeHtml(result.message)}</div>` : ""}
    </div>`;
}

export function createRemotesView(section) {
  let remotes = undefined; // parsed rf.info; null when it couldn't be read
  let overrides; // the models picked for remotes, by rfid; undefined on an older hub, which can't keep them
  let savingModel = false;
  let remotesBusy = false; // the hub says a pairing window is open
  let windowSeconds = DEFAULT_WINDOW;
  let pairing = null; // { endsAt } while this page holds a window open
  let outcome = null; // pairOutcome of the last window
  let pairResultAbort = null; // aborts this view's pairing dialog when it is left
  let multiRemote = false; // the hub runs the multi-remote hal
  let unpairing = 0; // slot being unpaired
  let addingKeys = false; // saving the activity maps a paired remote lacks
  let timer = null;
  // The screen remote's background: undefined while loading, null when no
  // remote with a screen has synced with the hub, false when the hub has no
  // background API (an older hub), else readBackground()'s model.
  let background = undefined;
  let backgroundBusy = false;
  // A picture being framed: { image, name, zoom, panX, panY } until uploaded or cancelled.
  let framing = null;
  let drag = null; // { x, y } while the preview is dragged
  let accountSlot = 0;

  section.innerHTML = `<div class="page" id="remotesRoot"></div>`;
  const root = section.querySelector("#remotesRoot");
  /* The Background card lives in its own element that render() puts back in
     place rather than rebuilding: the page re-renders on every hub update,
     which would detach the canvas, the zoom slider and a pending file choice
     mid-gesture. renderBackground() redraws it when its own state changes.
     The file input sits outside the page so a picked file always arrives. */
  const backgroundHost = document.createElement("div");
  /* The diagnostics card is kept the same way, and its <details> is made once:
     only its body is redrawn, on the card's own polling, so a page re-render
     never closes it and a keyboard user never loses the summary or a button. */
  const diagHost = document.createElement("div");
  diagHost.innerHTML = `${sectionLabel("Remote setup diagnostics")}
    <details class="m-card remotes-diag" data-diag-card>
      <summary>When a remote with a screen won't finish setting up</summary>
      <div class="remotes-diag-body" data-diag-body></div>
    </details>`;
  const diagDetails = diagHost.querySelector("details");
  const diagBody = diagHost.querySelector("[data-diag-body]");
  const diag = createDiagnosticsController({
    api,
    pausePolling: hub.pausePolling,
    resumePolling: hub.resumePolling,
    confirmSendHubAccount: confirmHubAccount,
    onChange: () => {
      renderDiagnostics();
      /* While a first sync is being watched, the pairing card's guidance
         changes with each diagnostics read. */
      if (!pairing && firstSyncGuidance(outcome, diag.state.snapshot)) render();
    },
  });
  const fileInput = document.createElement("input");
  fileInput.type = "file";
  fileInput.accept = "image/*";
  fileInput.hidden = true;
  section.append(fileInput);

  const busy = () => Boolean(pairing) || Boolean(unpairing) || addingKeys || savingModel;
  const paired = () => remotes?.remotes ?? [];
  // One entry per model: remotes of one model share its maps.
  const models = () => remoteModels(paired());
  // Paired models with keys per activity: with a screen, or without one.
  const keyRemotes = () => models().filter((r) => r.role === "screen" || r.role === "no-screen");

  function remoteRow(r) {
    // A screen remote other than the Touch shows its skin, which tells which model it is.
    const skin = r.role === "screen" && r.short === "screen remote" && r.skinId ? ` · skin ${r.skinId}` : "";
    const twins = paired().filter((o) => o.equadId === r.equadId && o.slot !== r.slot).map((o) => o.slot);
    const shares = twins.length ? ` · same buttons as slot ${twins.join(", ")}` : "";
    const manual = r.override ? " · model set manually" : "";
    return listRow({
      title: r.name,
      subtitle: `Slot ${r.slot}${manual}${skin}${shares}`,
      leading: iconTile("settings_remote", { size: 44, tone: "hub" }),
      trailing: `<button type="button" class="btn btn-text btn-sm" data-unpair="${r.slot}"${busy() || remotesBusy ? " disabled" : ""}>${unpairing === r.slot ? "Unpairing…" : "Unpair"}</button>`,
    }) + (r.role === "screen" && overrides ? modelRow(r) : "");
  }

  /* Which model a remote with a screen is, for when the hub has it wrong. */
  function modelRow(r) {
    const options = [["0", "Automatic"], ...SCREEN_SKIN_IDS.map((id) => [String(id), remoteKindName(r.equadId, id)])];
    return `<label class="m-row">Model <select data-model="${escapeHtml(r.rfid)}" aria-label="Model of the remote in slot ${r.slot}"${busy() ? " disabled" : ""}>${options.map(([id, name]) =>
      `<option value="${id}"${id === (r.override || "0") ? " selected" : ""}>${escapeHtml(name)}</option>`).join("")}</select></label>`;
  }

  function remotesCard() {
    let body;
    if (remotesBusy && !pairing) {
      body = `<p class="list-note">A pairing window is open on the hub. The list shows again when it closes.</p>`;
    } else if (remotes === undefined) {
      body = `<div class="m-center remotes-loading">${spinner("Loading")}</div>`;
    } else if (remotes === null) {
      body = `<p class="list-note">The hub's radio didn't list its remotes. Try Refresh.</p>`;
    } else if (!remotes.remotes.length) {
      body = `<p class="list-note">No remotes are paired with this hub.</p>`;
    } else {
      body = `<div class="m-list">${remotes.remotes.map(remoteRow).join("")}</div>
        <p class="list-note">${remotes.remotes.length} of ${RF_SLOTS} radio slots used.</p>`;
    }
    return `${sectionLabel("Paired with this hub")}
      <div class="m-card">
        <div class="m-card-head"><span>Remotes</span>
          <button type="button" class="btn btn-text btn-sm" data-act="refresh"${busy() ? " disabled" : ""}>Refresh</button>
        </div>
        ${body}
      </div>`;
  }

  function outcomeNotice() {
    if (!outcome) return "";
    const list = (items) => items.map((r) => `${escapeHtml(r.name)} in slot ${r.slot}`).join(", ");
    const kept = (outcome.remotes ?? []).filter((r) => !outcome.added.some((a) => a.slot === r.slot));
    const keptText = kept.length ? ` Still paired: ${list(kept)}.` : "";
    switch (outcome.status) {
      case "paired": {
        const replaced = outcome.replaced.length
          ? ` It replaced the older ${list(outcome.replaced)}; ${multiRemote ? "the hub keeps one remote with a screen and one keyboard" : "the hub keeps one remote of each kind"}.`
          : "";
        const sharing = outcome.sharing?.length
          ? ` It does the same as the other ${escapeHtml(outcome.sharing[0].short)}: remotes of one model share their buttons.`
          : "";
        return `<div class="notice notice-ok" role="status"><strong>Paired:</strong> ${list(outcome.added)}.${replaced}${sharing}${keptText}</div>`;
      }
      case "lost":
        return `<div class="notice notice-error" role="alert"><strong>A remote of another kind is no longer paired:</strong> ${list(outcome.lost)}.${outcome.added.length ? ` Joined: ${list(outcome.added)}.` : ""} Pair it again with its own steps.</div>`;
      case "already":
        return `<div class="notice notice-ok" role="status"><strong>Paired:</strong> that remote was already this hub's, so it kept its slot and nothing else changed.${keptText}</div>`;
      case "timeout":
        return `<div class="notice notice-warn" role="status">No remote joined while the window was open. Check the remote's battery, keep it near the hub, and hold the keys until the window closes.</div>`;
      default:
        return `<div class="notice notice-warn" role="status">The window closed, but the hub's radio didn't list its remotes afterwards. Refresh to see what's paired.</div>`;
    }
  }

  /* The first-sync guidance right where the pairing outcome shows: open,
     not behind a summary, and updated from the diagnostics capture the
     page starts when a screen remote pairs. */
  function firstSyncCard() {
    const guidance = firstSyncGuidance(outcome, diag.state.snapshot);
    if (!guidance) return "";
    const classes = {
      done: "notice-ok",
      syncing: "notice-info",
      waiting: "notice-info",
      cradle: "notice-info",
      next: "notice-warn",
      conflict: "notice-error",
      error: "notice-error",
    };
    const sequence = guidance.kind === "cradle" || guidance.kind === "waiting" ? cradleSequenceCard() : "";
    return `<div class="notice ${classes[guidance.kind] || "notice-info"}" role="status" data-first-sync="${escapeHtml(guidance.kind)}">
        <strong>${escapeHtml(guidance.title)}.</strong> ${escapeHtml(guidance.text)}
      </div>${sequence}`;
  }

  function pairCard() {
    if (pairing) {
      const left = Math.max(0, Math.ceil((pairing.endsAt - Date.now()) / 1000));
      return `${sectionLabel("Pair a remote")}
        <div class="m-card remotes-pairing" aria-live="polite">
          <div class="m-card-head"><span>Pairing window open</span>${spinner("Pairing")}</div>
          <p><strong>Put the remote in pairing mode now.</strong> ${escapeHtml(SMART_CONTROL_STEPS)}</p>
          <p class="list-note">${left > 0 ? `${left} s left.` : "Closing the window…"} Don't press the button on the hub while it's open.</p>
          ${screenProvisioningCard()}
        </div>`;
    }
    const full = paired().length >= RF_SLOTS;
    const options = WINDOWS.map((s) => `<option value="${s}"${s === windowSeconds ? " selected" : ""}>${s} seconds</option>`).join("");
    return `${sectionLabel("Pair a remote")}
      <div class="m-card">
        <p>The hub opens its pairing window. While it's open, put the remote in pairing mode. ${escapeHtml(PAIR_STEPS_SENTENCE)} Other remotes use their own pairing steps.</p>
        <p class="list-note">${multiRemote
          ? "Remotes without a screen can be paired more than once: a second remote of the same model joins the first, and the two share their buttons. A remote with a screen (or a Harmony keyboard) still replaces an older one."
          : "The hub keeps one remote of each kind: a new remote replaces an older one of the same kind, and remotes of other kinds stay paired."} The radio has ${RF_SLOTS} slots. Nothing goes through Logitech's servers.</p>
        ${multiRemote ? "" : `<p class="list-note">To pair two remotes of the same model, turn on <a href="#settings">Multiple remotes of one model</a> in Settings (experimental).</p>`}
        ${outcomeNotice()}
        ${firstSyncCard()}
        ${screenProvisioningCard()}
        <div class="actions">
          <label class="remotes-window">Window <select data-window${busy() ? " disabled" : ""}>${options}</select></label>
          <button type="button" class="btn btn-filled" data-act="pair"${busy() || remotesBusy || full ? " disabled" : ""}>Open pairing window</button>
        </div>
        ${full ? `<p class="list-note">All ${RF_SLOTS} slots are used. Unpair a remote to pair another.</p>` : ""}
      </div>`;
  }

  /* Where this remote's keys differ from the other paired remotes' in an
     activity, in this remote's words; "" when they're alike. */
  function keyDifference(p, others) {
    if (!p) return "";
    if (!p.hasMap) return "No keys here yet";
    const name = (o) => (others.length > 1 ? `the ${others.find((r) => r.equadId === o.remote)?.short ?? "other remote"}` : "the other remote");
    return p.others.filter((o) => o.hasMap).flatMap((o) => [
      o.differ.length && `different on ${name(o)}: ${o.differ.join(", ")}`,
      o.mineOnly.length && `not on ${name(o)}: ${o.mineOnly.join(", ")}`,
      o.theirsOnly.length && `only on ${name(o)}: ${o.theirsOnly.join(", ")}`,
    ]).filter(Boolean).join(" · ");
  }

  /* The same card for every remote with keys: a row per activity opening
     that remote's keys (and, for a remote with a screen, its screen and
     gestures). */
  function activitiesCard(remote) {
    const acts = hub.activities();
    const what = remote.role === "screen" ? "On-screen buttons, hard keys and gestures" : "Its keys";
    const others = keyRemotes().filter((r) => r.equadId !== remote.equadId && hasRemoteMaps(hub.state.config, r.equadId));
    const byActivity = new Map(keyComparison(hub.state.config, remote.equadId, others.map((r) => r.equadId)).map((p) => [p.activityId, p]));
    const every = others.length > 1 ? "all your remotes" : "both remotes";
    const notes = [
      others.length && `<p class="list-note">Keys work the same on ${every}: a key you change goes on ${others.length > 1 ? "all of them" : "both"} unless you set it for one remote only.</p>`,
      remote.role === "screen" && !remote.tested
        && `<p class="list-note">Remotes with a screen share these maps, but this editor hasn't been tested on this model yet.</p>`,
    ].filter(Boolean).join("");
    return `<div class="m-card">
        <div class="m-card-head"><span>Buttons for each activity</span></div>
        <p class="list-note">${what}, set per activity.</p>
        ${notes}
        ${acts.length
          ? `<div class="m-list">${acts.map((a) => {
              const id = String(a["Id-"]);
              return listRow({
                title: hub.activityName(a),
                subtitle: keyDifference(byActivity.get(id), others) || undefined,
                href: `#touch/${encodeURIComponent(id)}/${encodeURIComponent(remote.equadId)}`,
                chevron: true,
              });
            }).join("")}</div>`
          : `<p class="list-note">This hub has no activities yet.</p>`}
      </div>`;
  }

  /* A remote without a screen has three activity buttons, in its own root map. */
  function activityButtonsCard(remote) {
    const rows = readActivityButtons(hub.state.config, remote.equadId).rows;
    const name = (id) => {
      if (id === null) return "set elsewhere";
      if (!id) return "nothing";
      const activity = hub.activityById(id);
      return activity ? hub.activityName(activity) : "deleted activity";
    };
    const summary = rows.map((r) => `${r.label}: ${name(r.press)}`).join(" · ");
    return `<div class="m-card">
        <div class="m-card-head"><span>Activity buttons</span></div>
        <div class="m-list">${listRow({
          title: ACTIVITY_BUTTONS.map((b) => b.label).join(", "),
          subtitle: summary,
          href: `#activitybuttons/${encodeURIComponent(remote.equadId)}`,
          chevron: true,
        })}</div>
      </div>`;
  }

  /* The remote's home control and + / − buttons: one row for every
     activity (its root map), then a row per activity for its overrides. */
  function homeButtonsCard(remote) {
    const row = (title, href) => listRow({ title, href, chevron: true });
    // A remote with a screen: only the Elite and the 950 have these buttons.
    const screen = remote.equadId !== COMPANION_EQUAD;
    const base = screen ? "#homebuttons/screen" : "#homebuttons";
    const facts = homeRemote(screen ? SCREEN_EQUAD : COMPANION_EQUAD, screen ? screenVariantSkin(remote.skinIds) : "");
    const labels = facts.buttons.map((b) => b.label).join(", ");
    const note = screen
      ? `${labels} and + / − on a ${facts.name}. An activity follows these unless it has its own.`
      : `${labels} and + / −. An activity follows these unless it has its own.`;
    return `<div class="m-card">
        <div class="m-card-head"><span>Home control buttons</span></div>
        <p class="list-note">${note}</p>
        <div class="m-list">${[
          row("Every activity", base),
          ...hub.activities().map((a) => row(hub.activityName(a), `${base}/${encodeURIComponent(String(a["Id-"]))}`)),
        ].join("")}</div>
      </div>`;
  }

  /* A remote with keys (with or without a screen) that has no map for some
     activities: say what that means and offer the fix. Hub updates and
     pairing add them automatically; this is the manual fallback. */
  function missingKeysNotice(remote) {
    const missing = missingRemoteActivityMaps(hub.state.config, [remote.equadId]);
    if (!missing.length) return "";
    const names = missing.map((m) => escapeHtml(m.name)).join(", ");
    const effect = remote.role === "screen"
      ? "this remote's physical buttons do nothing."
      : "the hub ignores every key on this remote, Off included.";
    return `<div class="notice notice-warn" role="status">
        <strong>This remote has no keys for ${missing.length === 1 ? "one activity" : `${missing.length} activities`}:</strong> ${names}.
        While ${missing.length === 1 ? "it" : "one of them"} runs ${effect}
        <div class="actions"><button type="button" class="btn btn-filled btn-sm" data-act="add-keys"${busy() || remotesBusy ? " disabled" : ""}>${addingKeys ? "Adding…" : "Add its keys"}</button></div>
      </div>`;
  }

  /* Give every paired remote with keys (screen or no-screen) a map for each
     activity it has none for. One save for all of them; nothing else in
     MapList changes. */
  async function addMissingKeys() {
    if (addingKeys || !hub.state.config) return;
    const { mapList, created } = buildRemoteActivityMapsMapList(hub.state.config, paired());
    if (!created.length) return;
    addingKeys = true;
    render();
    try {
      await saveMapList(mapList, {
        done: `Added the missing keys (${created.length === 1 ? "one activity map" : `${created.length} activity maps`}).`,
        check: (config) => remoteActivityMapsSaveOutcome(config, created),
      });
    } finally {
      addingKeys = false;
      render();
    }
  }

  /* The screen remote's background: what's on it, the pictures saved for it,
     and a new picture to frame and upload. The hub keeps one remote with a
     screen, so this is that remote's. */
  function backgroundCard() {
    if (background === false) return "";
    const off = backgroundBusy;
    let body;
    if (background === undefined) {
      body = `<div class="m-center remotes-loading">${spinner("Loading")}</div>`;
    } else if (background === null) {
      body = `<p class="list-note">The hub doesn't have this remote's settings yet. Choose Sync remote in the remote's own settings, then Refresh.</p>`;
    } else if (framing) {
      body = `<p class="list-note">Drag the picture to place it and use the slider to zoom. The frame is the remote's screen.</p>
        <div class="remotes-bg">
          <canvas class="remotes-bg-screen" width="${SCREEN.width}" height="${SCREEN.height}" data-bg-preview aria-label="New background"></canvas>
          <div class="remotes-bg-frame">
            <label>Zoom <input type="range" min="1" max="4" step="0.05" value="${framing.zoom}" data-bg-zoom${off ? " disabled" : ""}></label>
            <div class="actions">
              <button type="button" class="btn btn-text btn-sm" data-act="bg-cancel"${off ? " disabled" : ""}>Cancel</button>
              <button type="button" class="btn btn-filled btn-sm" data-act="bg-upload"${off ? " disabled" : ""}>${backgroundBusy ? "Saving…" : "Use as background"}</button>
            </div>
          </div>
        </div>`;
    } else {
      const now = background.isDefault ? "" : pictureUrl(background.current);
      const screen = now
        ? `<div class="remotes-bg-screen" role="img" aria-label="Current background" style="background-image:url('${now}')"></div>`
        : `<div class="remotes-bg-screen">Logitech's default background</div>`;
      const pictures = background.pictures.filter((p) => pictureUrl(p)).map((p) => `<button type="button" class="remotes-bg-thumb"
          title="Use this picture" aria-label="Use this picture" aria-pressed="${p === background.current}"
          data-bg-select="${escapeHtml(p)}" style="background-image:url('${pictureUrl(p, { small: true })}')"${off ? " disabled" : ""}></button>`).join("");
      body = `<div class="remotes-bg">
          ${screen}
          <div class="remotes-bg-frame">
            ${pictures ? `<div class="remotes-bg-pictures">${pictures}</div>` : ""}
            <div class="actions">
              ${background.isDefault ? "" : `<button type="button" class="btn btn-text btn-sm" data-act="bg-default"${off ? " disabled" : ""}>Logitech's default</button>`}
              <button type="button" class="btn btn-filled btn-sm" data-act="bg-choose"${off ? " disabled" : ""}>Choose picture…</button>
            </div>
          </div>
        </div>
        <p class="list-note">The hub keeps the last ${background.maxCount} pictures. After a change, choose Sync remote in the remote's own settings to see it. Nothing goes through Logitech's servers.</p>`;
    }
    return `<div class="m-card">
        <div class="m-card-head"><span>Background</span></div>
        ${body}
      </div>`;
  }

  async function loadBackground() {
    try {
      const reply = await api.getRemoteBackground();
      background = readBackground(reply.settings);
    } catch (error) {
      // An older hub has no background API: no card rather than an error.
      background = error.status === 404 ? false : null;
    }
    renderBackground();
  }

  function renderBackground() {
    backgroundHost.innerHTML = backgroundCard();
    drawPreview();
  }

  function drawPreview() {
    const canvas = backgroundHost.querySelector("canvas[data-bg-preview]");
    if (!canvas || !framing) return;
    const r = cropRect(framing.image.naturalWidth, framing.image.naturalHeight, framing);
    const ctx = canvas.getContext("2d");
    ctx.imageSmoothingQuality = "high";
    ctx.drawImage(framing.image, r.x, r.y, r.width, r.height, 0, 0, canvas.width, canvas.height);
  }

  /* Read the file as a data: URL, not a blob: one: the desktop app's and
     the web gateway's Content-Security-Policy allow only 'self' and data:
     images, so a blob: URL was blocked and every background upload failed
     there ("That file isn't a picture the browser can open."). This is the
     same fix favourites' logos and activity icon uploads already use; it
     needs no wider CSP in either place. */
  function chooseFile(file) {
    if (!file) return;
    const refuse = () => snackbar("That file isn't a picture the browser can open.", { error: true });
    const reader = new FileReader();
    reader.onerror = refuse;
    reader.onload = () => {
      const image = new Image();
      image.onload = () => {
        framing = { image, zoom: 1, panX: 0, panY: 0 };
        renderBackground();
      };
      image.onerror = refuse;
      image.src = String(reader.result ?? "");
    };
    reader.readAsDataURL(file);
  }

  function stopFraming() {
    framing = null;
    drag = null;
  }

  /* The framed picture as the hub stores it: a small palette PNG under the
     hub's cap, made from the canvas pixels (remote-background-model.js).
     The canvas's own PNG is RGBA and a photo makes it 100 KB or more; at
     the ~7 KB/s a screen remote pulls pictures at, that fetch outlasts the
     hub watchdog and reboots the hub (#463). Null when even 16 colours are
     still too big: the card refuses it in plain words. */
  function pngOf(size) {
    const canvas = document.createElement("canvas");
    canvas.width = size.width;
    canvas.height = size.height;
    const r = cropRect(framing.image.naturalWidth, framing.image.naturalHeight, framing);
    const ctx = canvas.getContext("2d");
    ctx.imageSmoothingQuality = "high";
    ctx.drawImage(framing.image, r.x, r.y, r.width, r.height, 0, 0, size.width, size.height);
    const pixels = ctx.getImageData(0, 0, size.width, size.height).data;
    return backgroundPicture(size.width, size.height, pixels);
  }

  function uploadBackground() {
    const image = pngOf(SCREEN);
    const thumbnail = image && pngOf(THUMBNAIL);
    if (!image || !thumbnail) {
      snackbar(pictureTooLargeMessage(), { error: true });
      return;
    }
    saveBackground(uploadRequest(image.dataUrl, thumbnail.dataUrl));
  }

  async function saveBackground(body) {
    if (backgroundBusy) return;
    backgroundBusy = true;
    renderBackground();
    try {
      const reply = await api.setRemoteBackground(body);
      snackbar(savedMessage(reply));
      if (body.action === "upload") stopFraming();
    } catch (error) {
      snackbar(savedMessage({ ok: false, error: error.message }), { error: true });
    } finally {
      backgroundBusy = false;
    }
    await loadBackground();
  }

  /* -- Remote setup diagnostics ------------------------------------------- */

  const TONE_CLASS = { ok: "notice-ok", info: "notice-info", pending: "notice-info", warn: "notice-warn", error: "notice-error" };
  const ROW_MARK = { ok: "OK", warn: "Check", error: "Problem", muted: "" };

  /* #278: "Repair hub setup", for a hub left in mode 2. The steps are the
     hub's own words, shown before anything is sent, and the button asks once
     more. After it the hub restarts; the notice follows it until it is back. */
  function repairCard(verdict, status, working) {
    const done = diag.state.repaired;
    if (done) {
      const copy = done.backup || "preferences.mode2.bak";
      const text = done.phase === "back"
        ? done.doctor
          ? "The hub is back and repaired its setup as it started. What it changed is listed under Repairs the hub made. Run the check again, then put the remote on its cradle."
          : `The hub is back. Its setup mode is now 3 and the old file is kept as ${copy}. Run the check again, then put the remote on its cradle.`
        : done.phase === "late"
          ? "The hub did not answer within six minutes. Check that it has power, give it a few more minutes, then press Refresh."
          : `${done.message || "The hub's setup was repaired and the hub is restarting."} This page asks the hub whether it is back every ${REPAIR_POLL_MS / 1000} seconds.`;
      const tone = done.phase === "back" ? "notice-ok" : done.phase === "late" ? "notice-warn" : "notice-info";
      return `<div class="notice ${tone}" role="status" data-diag-repair-status="${escapeHtml(done.phase)}">
          ${done.phase === "restarting" ? `${spinner("Restarting")} ` : ""}${escapeHtml(text)}
        </div>`;
    }
    const offer = verdict?.repair;
    if (!offer?.available) return "";
    const disabled = working || status.running ? " disabled" : "";
    return `<div class="remotes-diag-repair" data-diag-repair>
        <p class="remotes-diag-lead">Repair hub setup will</p>
        <ol class="remotes-diag-steps">${offer.steps.map((step) => `<li>${escapeHtml(step)}</li>`).join("")}</ol>
        ${offer.keeps ? `<p class="list-note">${escapeHtml(offer.keeps)}</p>` : ""}
        ${status.running ? `<p class="list-note">Stop the check first: the restart would end it.</p>` : ""}
        <div class="actions"><button type="button" class="btn btn-filled" data-diag="repair"${disabled}>${diag.state.busy === "repairing" ? "Repairing…" : "Repair hub setup"}</button></div>
      </div>`;
  }

  function diagnosticsBody() {
    const snap = diag.state.snapshot;
    if (snap === undefined) return `<div class="m-center remotes-loading">${spinner("Loading")}</div>`;
    if (snap === false) {
      return `<p class="list-note">This hub's software is older than the setup check. Update the hub's Melodious software, then open this again.</p>`;
    }
    if (snap === null) {
      return `<p class="list-note">${escapeHtml(diag.state.error || "The hub didn't answer.")}</p>
        <div class="actions"><button type="button" class="btn btn-text btn-sm" data-diag="refresh">Try again</button></div>`;
    }
    const verdict = diagnosticsVerdict(snap);
    const status = diagnosticsCaptureStatus(snap);
    const working = Boolean(diag.state.busy) && diag.state.busy !== "loading";
    const accountRemotes = diagnosticsScreenRemotes(snap);
    if (!accountRemotes.some((r) => r.slot === accountSlot)) accountSlot = accountRemotes[0]?.slot || 0;
    const rows = diagnosticsChecks(snap).map((r) => `<li class="remotes-diag-row remotes-diag-${r.tone}">
        <span class="remotes-diag-label">${escapeHtml(r.label)}</span>
        <span class="remotes-diag-value">${ROW_MARK[r.tone] ? `<b>${ROW_MARK[r.tone]}</b> ` : ""}${escapeHtml(r.value)}</span>
      </li>`).join("");
    const verdictBox = verdict
      ? `<div class="notice ${TONE_CLASS[verdict.tone]}" role="${verdict.tone === "error" ? "alert" : "status"}" data-diag-verdict="${escapeHtml(verdict.code)}">
          <strong>${escapeHtml(verdict.title)}</strong>${verdict.pending ? ` ${spinner("Checking")}` : ""}
          ${verdict.detail ? `<p>${escapeHtml(verdict.detail)}</p>` : ""}
        </div>`
      : "";
    const start = status.running
      ? `<button type="button" class="btn btn-filled" data-diag="stop"${working ? " disabled" : ""}>${diag.state.busy === "stopping" ? "Stopping…" : "Stop"}</button>
         <button type="button" class="btn btn-text" data-diag="restart"${working ? " disabled" : ""}>Start over</button>`
      : `<button type="button" class="btn btn-filled" data-diag="start"${working ? " disabled" : ""}>${diag.state.busy === "starting" ? "Starting…" : "Start 5-minute check"}</button>`;
    const doctorLog = diagnosticsDoctorLog(snap);
    const doctorBox = doctorLog.length
      ? `<p class="remotes-diag-lead">Repairs the hub made</p>
        <ul class="remotes-diag-steps" data-diag-doctor>${doctorLog.map((l) => `<li>${escapeHtml(l)}</li>`).join("")}</ul>
        <p class="list-note">Each repair kept a copy of the file it changed on the hub.</p>`
      : "";
    return `${verdictBox}${repairCard(verdict, status, working)}${diagnosticsAccountCard(snap, diag.state, accountSlot)}
      <ul class="remotes-diag-rows" aria-label="Hub checks">${rows}</ul>
      ${doctorBox}
      <p class="remotes-diag-lead">To run the check</p>
      <ol class="remotes-diag-steps">${DIAGNOSTICS_STEPS.map((s) => `<li>${escapeHtml(s)}</li>`).join("")}</ol>
      <p class="remotes-diag-status" role="status" aria-live="polite" data-diag-status="${escapeHtml(status.state)}">${escapeHtml(status.text)}</p>
      ${status.running ? `<p class="list-note">This page's own background updates are paused while the check runs, so the hub's log stays clear. Keep this page open.</p>` : ""}
      ${diag.state.error ? `<div class="notice notice-error" role="alert">${escapeHtml(diag.state.error)}</div>` : ""}
      <div class="actions">
        ${status.running ? "" : `<button type="button" class="btn btn-text btn-sm" data-diag="refresh"${working ? " disabled" : ""}>Refresh</button>`}
        <button type="button" class="btn btn-text" data-diag="download"${working ? " disabled" : ""}>${diag.state.busy === "downloading" ? "Preparing…" : "Download redacted diagnostics"}</button>
        ${start}
      </div>
      <p class="list-note">The download is one text file: the hub's version and firmware, these checks, the verdict and the log lines the check kept. The hub masks email addresses, Wi-Fi names and passwords, MAC and IP addresses and account, remote and webhook ids before a line is kept. Look it over, then attach it to the GitHub issue.</p>`;
  }

  function diagnosticsCard() {
    return `<p class="list-note">This reads the setup the hub keeps for its remotes, then watches for five minutes what a remote asks the hub for, and says where setup stops. Nothing leaves your network.</p>
      ${diagnosticsBody()}`;
  }

  /* Redrawn only when it would change, and never between a button's press and
     its release: a poll that lands in between would replace the button and the
     click would be lost. A button that had the keyboard focus gets it back. */
  let diagHtml = "";
  let diagPressed = false;
  let diagDeferred = false;

  function renderDiagnostics() {
    if (!diagDetails.open) return;
    if (diagPressed) {
      diagDeferred = true;
      return;
    }
    const html = diagnosticsCard();
    if (html === diagHtml) return;
    const focused = diagBody.contains(document.activeElement) ? document.activeElement.dataset?.diag : undefined;
    diagHtml = html;
    diagBody.innerHTML = html;
    if (focused) {
      const again = diagBody.querySelector(`[data-diag="${focused}"]:not([disabled])`);
      if (again) again.focus();
    }
  }

  diagHost.addEventListener("pointerdown", (event) => {
    if (event.target.closest("[data-diag]")) diagPressed = true;
  });
  for (const type of ["pointerup", "pointercancel"]) {
    document.addEventListener(type, () => {
      if (!diagPressed) return;
      diagPressed = false;
      if (diagDeferred) {
        diagDeferred = false;
        setTimeout(renderDiagnostics, 50);
      }
    });
  }

  /* Opening it reads the hub. */
  diagDetails.addEventListener("toggle", () => {
    if (!diagDetails.open) return;
    if (diag.state.snapshot === undefined && !diag.state.busy) diag.load();
    else renderDiagnostics();
  });

  async function downloadDiagnostics() {
    const file = await diag.report();
    if (!file) return;
    const url = URL.createObjectURL(new Blob([file.text], { type: "text/plain;charset=utf-8" }));
    const link = document.createElement("a");
    link.href = url;
    link.download = file.filename;
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
    snackbar(`Saved ${file.filename}. Attach it to the GitHub issue.`);
  }

  async function repairHub() {
    const offer = diagnosticsVerdict(diag.state.snapshot)?.repair;
    if (!offer?.available || diag.running()) return;
    const ok = await confirmDialog({
      title: "Repair the hub's setup?",
      text: `${offer.steps.join(" ")} ${offer.keeps}`.trim(),
      confirmLabel: "Repair and restart",
    });
    if (ok) await diag.repair();
  }

  async function confirmHubAccount(slot) {
    const remote = diagnosticsScreenRemotes(diag.state.snapshot).find((r) => r.slot === Number(slot));
    if (!remote) return false;
    return confirmDialog({
      title: "Send hub account to remote?",
      text: sendHubAccountConfirmation(remote),
      confirmLabel: "Send hub account",
      destructive: true,
    });
  }

  diagHost.addEventListener("change", (event) => {
    if (event.target.matches("select[data-diag-account-slot]")) accountSlot = Number(event.target.value) || accountSlot;
  });

  diagHost.addEventListener("click", (event) => {
    const act = event.target.closest("[data-diag]")?.dataset.diag;
    if (act === "repair") repairHub();
    else if (act === "send-account") {
      const selected = diagBody.querySelector("select[data-diag-account-slot]")?.value;
      diag.sendHubAccount(Number(selected || event.target.closest("[data-diag]")?.dataset.slot));
    } else if (act === "start") diag.start();
    else if (act === "restart") diag.start({ restart: true });
    else if (act === "stop") diag.stop();
    else if (act === "refresh") diag.load();
    else if (act === "download") downloadDiagnostics();
  });

  /* One section per model: remotes of one model share its maps. */
  function remoteSection(remote) {
    let body;
    if (remote.role === "no-screen") body = `${missingKeysNotice(remote)}${activityButtonsCard(remote)}${activitiesCard(remote)}`;
    else if (remote.role === "screen") body = `${screenProvisioningCard()}${missingKeysNotice(remote)}${activitiesCard(remote)}<div data-bg-slot></div>`;
    else body = `<div class="m-card"><p class="list-note">Nothing to set for this remote here yet.</p></div>`;
    if (hasHomeButtons(remote)) body += homeButtonsCard(remote);
    const count = remote.slots.length;
    const shared = count > 1
      ? `<p class="list-note">These ${count} remotes ${new Set(remote.skinIds).size > 1 ? "both have a screen" : "are the same model"}, so they share these settings (slots ${remote.slots.join(", ")}).</p>`
      : "";
    return `${sectionLabel(count > 1 ? `${remote.name} × ${count}` : remote.name)}<div class="remotes-section">${shared}${body}</div>`;
  }

  function render() {
    if (section.hidden) return;
    if (!hub.state.config && !hub.state.configError) {
      root.innerHTML = `${remotesCard()}${pairCard()}<div data-diag-slot></div><div class="m-center">${spinner("Loading")}</div>`;
      root.querySelector("[data-diag-slot]")?.replaceWith(diagHost);
      return;
    }
    const sections = hub.state.config ? models().map(remoteSection).join("") : "";
    root.innerHTML = `${remotesCard()}${pairCard()}<div data-diag-slot></div>${sections}`;
    root.querySelector("[data-diag-slot]")?.replaceWith(diagHost);
    root.querySelector("[data-bg-slot]")?.replaceWith(backgroundHost);
  }

  async function loadRemotes() {
    try {
      const reply = await api.getRemotes();
      remotesBusy = Boolean(reply.pairing);
      if (!remotesBusy) {
        overrides = reply.modelOverrides;
        remotes = parseRfInfo(reply.reply, overrides);
        multiRemote = Boolean(reply.multiRemote);
      }
    } catch (_) {
      remotesBusy = false;
      remotes = null;
    }
    render();
  }

  /* A pairing dialog this view owns. Leaving the view aborts it (onHide),
     which closes the modal instead of stranding it over the next screen
     until OK is pressed; the pairing outcome still shows inline on this
     page (outcomeNotice), so nothing is lost by dismissing it. */
  async function pairDialog(options) {
    pairResultAbort = new AbortController();
    try {
      return await confirmDialog({ ...options, signal: pairResultAbort.signal });
    } finally {
      pairResultAbort = null;
    }
  }

  async function pair() {
    if (busy()) return;
    const now = paired().map((r) => `${r.name} (slot ${r.slot})`).join(", ");
    const rule = multiRemote
      ? "A remote without a screen joins alongside them, even one of a model already paired; a remote with a screen or a keyboard replaces an older one."
      : "A new remote of one of those kinds replaces that one; a remote of any other kind joins alongside them.";
    const ok = await pairDialog({
      title: "Open the pairing window?",
      text: now
        ? `Paired now: ${now}. ${rule}`
        : multiRemote ? "No remotes are paired with this hub now." : "The hub keeps one remote of each kind. No remotes are paired with it now.",
      confirmLabel: "Open window",
    });
    if (!ok) return;
    outcome = null;
    pairing = { endsAt: Date.now() + windowSeconds * 1000 };
    clearInterval(timer);
    timer = setInterval(render, 1000);
    render();
    try {
      const reply = await api.pairRemote({ seconds: windowSeconds });
      if (typeof reply.multiRemote === "boolean") multiRemote = reply.multiRemote;
      outcome = pairOutcome({ ...reply, overrides });
      if (outcome.remotes) remotes = parseRfInfo(reply.after, overrides);
      remotesBusy = false;
    } catch (error) {
      // 409 and 502 come before the window opens; anything else may come after.
      const message = error.status === 409 ? error.message || "A pairing window is already open on the hub. Wait for it to close."
        : error.status === 502 ? error.message
        : `No answer about the pairing window — ${error.message || "hub error"}. The list below shows what's paired now.`;
      snackbar(message, { error: true });
    } finally {
      clearInterval(timer);
      timer = null;
      pairing = null;
    }
    if (!outcome || outcome.status === "unknown") await loadRemotes();
    render();
    // A remote that just joined has no keys in the activities that already
    // exist; add them now instead of leaving it dead once one starts.
    if (outcome && (outcome.status === "paired" || outcome.status === "already")) {
      await hub.ensureConfig();
      await addMissingKeys();
    }
    const pairedText = pairedMessage(outcome);
    if (pairedText && !section.hidden) {
      await pairDialog({ title: "Remote paired", text: pairedText, confirmLabel: "OK", cancel: false });
    }
    /* A screen remote only asks the hub for its setup on charger power, so
       watch for that request from now on instead of leaving the user to
       find the diagnostics card themselves. The capture holds the page's
       own polling still and ends by itself after five minutes. */
    if (!section.hidden && firstSyncGuidance(outcome, null)) {
      diagDetails.open = true;
      void diag.start({ restart: true });
      render();
    }
  }

  async function unpair(slot) {
    const remote = paired().find((r) => r.slot === slot);
    if (!remote || busy()) return;
    const last = paired().length === 1;
    const ok = await confirmDialog({
      title: `Unpair the ${remote.short} in slot ${slot}?`,
      text: `It stops controlling this hub until you pair it again.${last ? " It's the only remote paired with this hub." : ""}`,
      confirmLabel: "Unpair",
      destructive: true,
    });
    if (!ok) return;
    unpairing = slot;
    outcome = null;
    render();
    try {
      const reply = await api.unpairRemote({ slot });
      snackbar(`Unpaired the ${remote.short} in slot ${slot}.`);
      const after = parseRfInfo(reply.after, overrides);
      if (after) remotes = after;
      else {
        // The hub unpaired it but couldn't list the slots afterwards: never keep
        // showing the old list; read it again (loadRemotes() shows the radio as
        // unavailable if that fails too).
        unpairing = 0;
        remotes = undefined;
        render();
        await loadRemotes();
      }
    } catch (error) {
      snackbar(error.message || "The hub didn't unpair that remote.", { error: true });
      unpairing = 0;
      await loadRemotes();
    }
    unpairing = 0;
    render();
  }

  async function setModel(rfid, skinId) {
    if (busy()) return;
    savingModel = true;
    render();
    try {
      const reply = await api.setRemoteModel({ rfid, skinId });
      overrides = reply.modelOverrides;
      remotes = parseRfInfo(reply.reply, overrides);
      snackbar("Saved the remote's model.");
    } catch (error) {
      snackbar(error.message || "The hub didn't save the remote's model.", { error: true });
      await loadRemotes();
    }
    savingModel = false;
    render();
    root.querySelector(`select[data-model="${CSS.escape(rfid)}"]`)?.focus();
  }

  root.addEventListener("change", (event) => {
    if (event.target.matches("select[data-window]")) {
      windowSeconds = Number(event.target.value) || DEFAULT_WINDOW;
    } else if (event.target.matches("select[data-model]")) {
      setModel(event.target.dataset.model, Number(event.target.value));
    }
  });

  fileInput.addEventListener("change", () => {
    const file = fileInput.files?.[0];
    fileInput.value = ""; // the same file can be chosen again
    chooseFile(file);
  });

  root.addEventListener("input", (event) => {
    if (framing && event.target.matches("input[data-bg-zoom]")) {
      framing.zoom = Number(event.target.value) || 1;
      drawPreview();
    }
  });

  /* Dragging the framing preview moves the picture under the frame. */
  root.addEventListener("pointerdown", (event) => {
    if (!framing || !event.target.matches("canvas[data-bg-preview]")) return;
    drag = { x: event.clientX, y: event.clientY };
    event.target.setPointerCapture?.(event.pointerId);
  });
  root.addEventListener("pointermove", (event) => {
    if (!drag || !framing || !event.target.matches("canvas[data-bg-preview]")) return;
    const { naturalWidth: w, naturalHeight: h } = framing.image;
    const pan = dragPan(framing, cropRect(w, h, framing), w, h,
      event.clientX - drag.x, event.clientY - drag.y, event.target.clientWidth);
    Object.assign(framing, pan);
    drag = { x: event.clientX, y: event.clientY };
    drawPreview();
  });
  for (const type of ["pointerup", "pointercancel"]) {
    root.addEventListener(type, () => { drag = null; });
  }

  root.addEventListener("click", (event) => {
    const act = event.target.closest("[data-act]")?.dataset.act;
    if (act === "refresh") {
      remotes = undefined;
      render();
      loadRemotes();
      hub.reloadConfig();
      background = undefined;
      renderBackground();
      loadBackground();
    } else if (act === "pair") pair();
    else if (act === "add-keys") addMissingKeys();
    else if (act === "bg-choose" && !backgroundBusy) fileInput.click();
    else if (act === "bg-cancel") { stopFraming(); renderBackground(); }
    else if (act === "bg-upload" && framing) uploadBackground();
    else if (act === "bg-default") saveBackground({ action: "default" });
    const picture = event.target.closest("[data-bg-select]")?.dataset.bgSelect;
    if (picture && picture !== background?.current) saveBackground({ action: "select", image: picture });
    const slot = event.target.closest("[data-unpair]")?.dataset.unpair;
    if (slot) unpair(Number(slot));
  });

  hub.subscribe(() => render());

  async function confirmLeave() {
    if (!pairing) return true;
    return confirmDialog({
      title: "Leave while the window is open?",
      text: "The hub keeps its pairing window open until it closes by itself. You won't see what changed here; Remotes shows the list again afterwards.",
      confirmLabel: "Leave",
    });
  }

  return {
    onShow() {
      renderDiagnostics();
      if (diagDetails.open && !diag.running()) diag.load();
      hub.ensureConfig();
      if (!pairing) {
        remotes = undefined;
        loadRemotes();
      }
      if (!framing) {
        background = undefined;
        renderBackground();
        loadBackground();
      }
      render();
    },
    onHide() {
      pairResultAbort?.abort();
      stopFraming();
    },
    confirmLeave,
  };
}
