/* Activities tab (#activities): the app's ActivitiesScreen. The running
   activity sits in a card with On-screen buttons, Open remote and Turn off;
   every other activity is a row with Start and a ⋮ menu (edit, set up
   buttons, the Touch's on-screen buttons, favorite channels when the
   activity changes channels on a device, try the buttons, time
   restrictions, the advanced editor, reorder, delete). Setup goes through
   the wizard (#wizard). */

import { getActivityRestrictions, saveActivity } from "../api.js";
import * as hub from "../state.js";
import { cloneJsonResource, deleteActivityGraph } from "../wizard-model.js";
import {
  confirmDialog,
  escapeHtml,
  icon,
  iconTile,
  imageTile,
  openMenu,
  screenTitle,
  sectionLabel,
  snackbar,
  spinner,
  statusDot,
  vibrate,
} from "../ui/shell.js";
import { channelDeviceId } from "./favorites-model.js";
import { activityIconName, activityImageUrl, activityKeys, deviceNamesFor } from "./remote-model.js";
import { describeRestrictions, isRestrictableId, startFailureText } from "./restrictions-model.js";
import { openRestrictionsSheet } from "./restrictions-sheet.js";

/* Fewer keys than this and the row warns, as the app does. */
const FEW_BUTTONS = 5;

export function createActivitiesHomeView(section) {
  let shown = "";
  let busy = false; // a delete or reorder is saving
  let counted = null; // the config the button counts below were made from
  let counts = new Map();
  let restrictions = {}; // activity id -> its time restrictions, from the hub
  let draft = null; // activity ids in the order shown, while it differs from the hub's

  section.innerHTML = `<div class="page" id="activitiesRoot"></div>`;
  const root = section.querySelector("#activitiesRoot");

  /* -- markup ------------------------------------------------------------------ */

  /* Keys an activity maps, counted once per loaded config: the list redraws
     on every state change, the maps only change with the config. */
  function buttonCount(id) {
    if (counted !== hub.state.config) {
      counted = hub.state.config;
      counts = new Map();
    }
    if (!counts.has(id)) counts.set(id, activityKeys(hub.state.config, id).size);
    return counts.get(id);
  }

  function hubLine() {
    const s = hub.state;
    let text = "Hub · connected";
    if (!s.configLoaded) text = "Hub · connecting…";
    else if (s.configError) text = "Hub · not connected";
    else if (!s.reachable) text = "Hub · not answering";
    const ok = s.configLoaded && !s.configError && s.reachable;
    return `<p class="m-title-sub">${statusDot(ok)}<span>${text}</span></p>`;
  }

  function titleMarkup() {
    return screenTitle("Activities", {
      subtitle: hubLine(),
      action: `<a class="icon-btn icon-btn-secondary" href="#wizard" aria-label="New activity" title="New activity">${icon("add")}</a>`,
    });
  }

  function runningCard(a, devices) {
    const id = String(a["Id-"]);
    const name = hub.activityName(a);
    const turningOff = hub.state.pendingId === "-1";
    return `<section class="run-card" aria-label="Running now">
        <div class="run-card-head">
          ${imageTile(activityImageUrl(a), activityIconName(a), { size: 52, tone: "primary" })}
          <div class="run-card-text">
            <p class="run-card-over">Running now</p>
            <h3 class="run-card-name">${escapeHtml(name)}${restrictedMark(id)}</h3>
            <p class="run-card-meta">${escapeHtml(deviceNamesFor(a, devices).join(" · "))}</p>
          </div>
          <a class="icon-btn" href="#touch/${encodeURIComponent(id)}" aria-label="On-screen buttons for ${escapeHtml(name)}" title="On-screen buttons">${icon("tune_outlined")}</a>
          ${channelDeviceId(a) ? `<a class="icon-btn" href="#favorites/${encodeURIComponent(id)}" aria-label="Favorite channels for ${escapeHtml(name)}" title="Favorite channels">${icon("star_outlined")}</a>` : ""}
          <a class="icon-btn" href="#wizard/${encodeURIComponent(id)}" aria-label="Edit ${escapeHtml(name)}" title="Edit">${icon("edit_outlined")}</a>
          <button type="button" class="icon-btn" data-menu-for="${escapeHtml(id)}" aria-haspopup="menu" aria-expanded="false" aria-label="More options for ${escapeHtml(name)}"${busy ? " disabled" : ""}>${icon("more_vert")}</button>
        </div>
        <div class="run-card-actions">
          <a class="btn btn-filled" href="#remote">${icon("settings_remote", { size: 20 })}Open remote</a>
          <button type="button" class="btn btn-danger" data-act="off"${turningOff ? " disabled" : ""}>
            ${turningOff ? spinner("Turning off") : icon("power_settings_new", { size: 20 })}Turn off
          </button>
        </div>
      </section>`;
  }

  function restrictedMark(id) {
    const text = describeRestrictions(restrictions[id]);
    return text ? `<span class="act-row-restricted" title="${escapeHtml(text)}">${icon("schedule", { size: 16, label: text })}</span>` : "";
  }

  function row(a, devices) {
    const id = String(a["Id-"]);
    const name = hub.activityName(a);
    const count = buttonCount(id);
    const meta = count < FEW_BUTTONS
      ? `<span class="act-row-warn">${icon("info_outlined", { size: 14 })}${count ? `Only ${count} button${count === 1 ? "" : "s"} set up` : "No buttons set up"}</span>`
      : `<span class="act-row-meta">${escapeHtml(deviceNamesFor(a, devices).join(" · ") || hub.activityTypeLabel(a))}</span>`;
    const start = hub.state.pendingId === id
      ? `<span class="act-row-busy">${spinner(`Starting ${name}`)}</span>`
      : `<button type="button" class="icon-btn icon-btn-raised" data-start="${escapeHtml(id)}" aria-label="Start ${escapeHtml(name)}" title="Start">${icon("play_arrow")}</button>`;
    return `<div class="act-row">
        ${imageTile(activityImageUrl(a), activityIconName(a), { size: 48, tone: "activity" })}
        <div class="act-row-text">
          <span class="act-row-name">${escapeHtml(name)}${restrictedMark(id)}</span>
          ${meta}
        </div>
        ${start}
        <button type="button" class="icon-btn" data-menu-for="${escapeHtml(id)}" aria-haspopup="menu" aria-expanded="false" aria-label="More options for ${escapeHtml(name)}"${busy ? " disabled" : ""}>${icon("more_vert")}</button>
      </div>`;
  }

  /* The order on screen: the hub's, unless moves are waiting for Apply. */
  function byDraftOrder(list) {
    const rank = new Map((draft ?? []).map((id, i) => [id, i]));
    return (a, b) =>
      (rank.get(String(a["Id-"])) ?? list.length) - (rank.get(String(b["Id-"])) ?? list.length)
      || (a.ActivityOrder ?? 0) - (b.ActivityOrder ?? 0);
  }

  function shownActivities() {
    const acts = hub.activities();
    return draft ? [...acts].sort(byDraftOrder(acts)) : acts;
  }

  function orderDirty() {
    if (!draft) return false;
    const hubIds = hub.activities().map((a) => String(a["Id-"]));
    const draftIds = draft.filter((id) => hubIds.includes(id));
    return draftIds.length !== hubIds.length || draftIds.some((id, i) => id !== hubIds[i]);
  }

  function orderBar() {
    return `<div class="act-note"><span>Order not saved yet</span><button type="button" class="btn btn-filled" data-act="apply-order"${busy ? " disabled" : ""}>Apply</button><button type="button" class="btn btn-text" data-act="discard-order"${busy ? " disabled" : ""}>Discard</button></div>`;
  }

  function markup() {
    const s = hub.state;
    if (!s.configLoaded) return `${titleMarkup()}<div class="m-center">${spinner("Loading activities")}</div>`;
    if (s.configError) {
      return `${titleMarkup()}<div class="m-empty">
          ${iconTile("wifi_off", { size: 64, tone: "error" })}
          <h2 class="m-empty-title">Can't reach your hub</h2>
          <p class="m-empty-body">${escapeHtml(s.configError.message || "The hub didn't answer.")}</p>
          <button type="button" class="btn btn-filled" data-act="retry">Try again</button>
        </div>`;
    }
    const acts = shownActivities();
    if (!acts.length) {
      return `${titleMarkup()}<div class="m-empty">
          ${iconTile("play_arrow", { size: 64, tone: "activity" })}
          <h2 class="m-empty-title">No activities yet</h2>
          <p class="m-empty-body">An activity turns on the right devices and sets up the remote for you.</p>
          <a class="btn btn-filled" href="#wizard">Create an activity</a>
        </div>`;
    }
    const devices = hub.devices();
    const running = acts.find((a) => String(a["Id-"]) === s.currentId) ?? null;
    const others = acts.filter((a) => a !== running);
    const stateNote = s.stateError
      ? `<p class="act-note">${icon("info_outlined", { size: 16 })}<span>Couldn't read what's on: ${escapeHtml(s.stateError.message)}</span></p>`
      : "";
    return `${titleMarkup()}
      ${stateNote}
      ${orderDirty() ? orderBar() : ""}
      <div class="acts">
        ${running ? runningCard(running, devices) : ""}
        ${running && others.length ? sectionLabel("Start something else", { muted: true }) : ""}
        ${others.map((a) => row(a, devices)).join("")}
      </div>`;
  }

  function render() {
    if (section.hidden) return;
    const html = markup();
    if (html === shown) return;
    // Rebuilding the list drops focus; put it back on the same control.
    const focused = document.activeElement;
    const keep = root.contains(focused)
      ? ["data-start", "data-menu-for", "data-act"].find((attr) => focused.hasAttribute(attr))
      : null;
    const keepValue = keep ? focused.getAttribute(keep) : "";
    shown = html;
    root.innerHTML = html;
    if (keep) root.querySelector(`[${keep}="${CSS.escape(keepValue)}"]`)?.focus();
  }

  /* -- actions ------------------------------------------------------------------- */

  async function start(id) {
    vibrate();
    location.hash = "#remote";
    await hub.setRunning(id);
    const err = hub.state.runError;
    if (err) snackbar(startFailureText(hub.activityName(hub.activityById(id)), err, hub.deviceName), { error: true });
  }

  async function turnOff() {
    vibrate();
    await hub.setRunning("-1");
    const err = hub.state.runError;
    if (err) snackbar(`Couldn't turn everything off — ${err.message || "hub error"}`, { error: true });
  }

  /* A delete or reorder writes the hub's whole setup; the latest copy is
     reloaded either way, so a refused save can simply be tried again. */
  async function mutate(fn, { done, failed }) {
    busy = true;
    render();
    try {
      await hub.ensureFreshConfig();
      await fn({ config: hub.state.config, revision: hub.state.config?.revision });
      if (done) snackbar(done);
    } catch (error) {
      snackbar(`${failed}: ${error.message || "hub error"}. The latest setup is reloaded; try again.`, { error: true });
    }
    busy = false;
    await hub.reloadConfig();
  }

  /* Reorder among the rows people see: the running activity sits in its card,
     so the neighbour may be two places away in the hub's order. The two
     activities swap; the running one keeps its place. */
  function neighbour(id, step) {
    const acts = shownActivities();
    const index = acts.findIndex((a) => String(a["Id-"]) === id);
    for (let i = index + step; i >= 0 && i < acts.length; i += step) {
      if (String(acts[i]["Id-"]) !== hub.state.currentId) return i - index;
    }
    return 0;
  }

  /* A move only changes the order on screen; Apply saves it. */
  function move(id, step) {
    const direction = neighbour(id, step);
    if (!direction) return;
    const ids = shownActivities().map((a) => String(a["Id-"]));
    const index = ids.indexOf(id);
    [ids[index], ids[index + direction]] = [ids[index + direction], ids[index]];
    draft = ids;
    if (!orderDirty()) draft = null;
    shown = "";
    render();
  }

  /* Apply saves the shown order once, ActivityList only. A failed save
     keeps the order on screen, so Apply can simply be tried again. */
  async function applyOrder() {
    busy = true;
    render();
    try {
      await hub.ensureFreshConfig();
      const config = hub.state.config;
      const activityList = cloneJsonResource(config.activityList ?? { Activities: [] });
      const list = activityList.Activities ?? [];
      list.sort(byDraftOrder(list));
      list.forEach((a, i) => { a.ActivityOrder = i; });
      await saveActivity({ baseRevision: config?.revision, activityList });
      draft = null;
    } catch (error) {
      snackbar(`Couldn't save the new order: ${error.message || "hub error"}. Try Apply again.`, { error: true });
    }
    busy = false;
    if (draft) {
      shown = "";
      render();
    } else {
      await hub.reloadConfig();
    }
  }

  function discardOrder() {
    draft = null;
    shown = "";
    render();
  }

  async function remove(id) {
    const name = hub.activityName(hub.activityById(id));
    const ok = await confirmDialog({
      title: `Delete “${name}”?`,
      text: "This removes the activity and its button setup from the hub and your universal remote.",
      confirmLabel: "Delete",
      destructive: true,
    });
    if (!ok) {
      root.querySelector(`[data-menu-for="${CSS.escape(id)}"]`)?.focus();
      return;
    }
    mutate((ctx) => deleteActivityGraph({ ...ctx, id }), { done: `Deleted “${name}”`, failed: `Couldn't delete “${name}”` });
  }

  /* The rows' clock marks come from here; an older hub without the route just
     shows none. */
  async function loadRestrictions() {
    try {
      restrictions = (await getActivityRestrictions()).activities ?? {};
    } catch {
      restrictions = {};
    }
    shown = "";
    render();
  }

  function editRestrictions(id, name) {
    openRestrictionsSheet({
      activityId: id,
      name,
      onSaved: (all) => {
        restrictions = all;
        shown = "";
        render();
      },
    }).dialog.addEventListener("close", () => {
      root.querySelector(`[data-menu-for="${CSS.escape(id)}"]`)?.focus();
    });
  }

  function openRowMenu(anchor) {
    const id = anchor.dataset.menuFor;
    const name = hub.activityName(hub.activityById(id));
    const path = encodeURIComponent(id);
    const running = id === hub.state.currentId;
    openMenu({
      anchor,
      label: `Options for ${name}`,
      items: [
        { id: "edit", label: "Edit", icon: "edit_outlined" },
        { id: "buttons", label: "Set up buttons", icon: "tune_outlined" },
        { id: "touch", label: "On-screen buttons", icon: "tune_outlined" },
        // As on the remote: favorites only where the activity changes channels.
        ...(channelDeviceId(hub.activityById(id)) ? [{ id: "favorites", label: "Favorite channels", icon: "star_outlined" }] : []),
        { id: "try", label: "Try the buttons", icon: "settings_remote_outlined" },
        { id: "restrictions", label: "Time restrictions", icon: "schedule", disabled: !isRestrictableId(id) },
        { id: "editor", label: "Advanced editor", icon: "build_outlined" },
        { id: "up", label: "Move up", icon: "keyboard_arrow_up", disabled: !neighbour(id, -1) },
        { id: "down", label: "Move down", icon: "keyboard_arrow_down", disabled: !neighbour(id, 1) },
        { id: "delete", label: running ? "Delete (stop it first)" : "Delete", icon: "delete_outlined", destructive: true, disabled: running },
      ],
      onSelect: (choice) => {
        if (choice === "edit") location.hash = `#wizard/${path}`;
        else if (choice === "buttons") location.hash = `#wizard/${path}/buttons`;
        else if (choice === "touch") location.hash = `#touch/${path}`;
        else if (choice === "favorites") location.hash = `#favorites/${path}`;
        else if (choice === "try") location.hash = `#remote/${path}`;
        else if (choice === "restrictions") editRestrictions(id, name);
        else if (choice === "editor") location.hash = `#editor/${path}`;
        else if (choice === "up") move(id, -1);
        else if (choice === "down") move(id, 1);
        else if (choice === "delete") remove(id);
      },
    });
  }

  /* -- events -------------------------------------------------------------------- */

  root.addEventListener("click", (event) => {
    const startBtn = event.target.closest("[data-start]");
    if (startBtn) {
      start(startBtn.dataset.start);
      return;
    }
    const menuBtn = event.target.closest("[data-menu-for]");
    if (menuBtn) {
      openRowMenu(menuBtn);
      return;
    }
    const act = event.target.closest("[data-act]")?.dataset.act;
    if (act === "off") turnOff();
    else if (act === "apply-order") applyOrder();
    else if (act === "discard-order") discardOrder();
    else if (act === "retry") hub.reloadConfig();
  });

  hub.subscribe(render);

  return {
    onShow() {
      shown = "";
      hub.ensureConfig();
      render();
      loadRestrictions();
    },
    onHide() {
      shown = "";
    },
    async confirmLeave() {
      if (busy) {
        snackbar("Saving to the hub… one moment");
        return false;
      }
      if (!orderDirty()) return true;
      const leave = await confirmDialog({
        title: "Discard your changes?",
        text: "The new order isn't saved.",
        confirmLabel: "Discard",
        destructive: true,
      });
      if (leave) draft = null;
      return leave;
    },
  };
}
