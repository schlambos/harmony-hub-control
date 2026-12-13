# Advanced editor rebuild: Phase 1 audit and design

Status: **built** (see section 12 for what changed from this design, after the
adversarial review). Sections 1 to 11 are the audit and design as approved;
section 12 overrides them where they differ. Base of the audit: `origin/main`
at `401d9412`.

Scope: the Advanced editor only (`#editor`, title "Advanced editor"). Every other screen keeps working unchanged.

## 1. Summary

- **#560 was not reproduced as a true no-op.** The rc3 editor has no path where Save does nothing for a healthy graph. It does have a silent-failure pattern: any `validateGraph()` error stops Save before the POST and prints the reason only in `#activityNotice`, which is 1,000+ px above the Save button. The most likely trigger for @Gazoonky is an editor-only rule that the hub does not enforce (duplicate activity name, or a role input name the device does not list). The basic editor never runs those rules. Details in section 4. His report needs three questions answered to settle it (section 4.5).
- **Root causes of the editor's bugs** are structural: a global singleton with its own copy of the config, load-time auto-repair that rewrites the whole graph, one validator that has drifted from the hub's and from the wizard's, a save that reports only through a far-away notice, and three stacked CSS layers.
- **Design.** Rebuild as ES modules (`advanced-editor-model.js`, `advanced-editor-rules.js`, `advanced-editor.js`) in the same model/view split as `touch-model.js` and `wizard-model.js`. The model owns one draft of the selected activity and derives dirty state. Every edit applies on input. Save builds its payload from the fresh hub config with only that activity's slices replaced. Raw JSON stays as an expert view that applies live when valid and blocks Save when not. The hub's legacy page loses its activity panel.
- **Phases.** Eight steps, about 15 working days in total. Only step 0 (save feedback on the existing editor, about half a day) is realistic for rc4. The new editor ships opt-in at `#editor-beta` in rc5 and becomes the default after one release of use.

## 2. Evidence base and what was not done

| Item | Done |
|---|---|
| Read `activity-ui.js` (3,131 lines), `activities.js`, the CSS layers, `wizard-model.js` save path, `map-save.js`, `codexactivity.lua` `validateGraph()` / `commitActivityResources()`, `routes_activities.c` | yes |
| Read issues #560, #547, #546, #201, #178, #86, #193, #189, #293, #214, #114, #248 and the fixing PRs (#556, #565) | yes |
| `v2.6.0-rc3` web sim (`/private/.../rc3-sim`, port 8791) driven with a headless browser | yes |
| `main` (`401d9412`) web sim, same probes | yes |
| rc3 desktop app (`Melodious-2.6.0-rc3-arm64.zip`) against the rc3 sim | yes |
| Hub VM | no (a UI bug does not need it) |
| Hub 1 (`192.168.0.123`) | **not touched** |
| `USER_PAIN_POINTS_ANALYSIS.md` | grepped: only #201 and #214 are about the editor. `FRONTEND_REDESIGN_HANDOFF.md` is not in the checkout. |

The stock sim fixture references devices missing from its truncated DeviceList, so it reproduces the *missing-device* case (the one #565 fixed), not @Gazoonky's. For the #560 probes I rewrote a copy of the fixture so every referenced device exists, which isolates other causes.

Closed-issue search: `gh issue list --search "advanced editor"` returns only #178, #193, #201, #214, #546, #547, #560. #86, #189, #293, #114 and #248 reached the editor through the guides ("use Advanced JSON") rather than through bugs in it.

## 3. Audit A1: feature inventory

"Elsewhere" lists other screens that write the same field. **Only here** means no other screen on web/desktop can change it.

| Feature | Fields / hub data | Editor control | Elsewhere | 
|---|---|---|---|
| Activity name | `Name`, `ActivityDisplayName` | Setup tab text box | Wizard |
| Activity kind | `Type`, `ActivityGroup` (4 known pairs, unknown shown as "Custom type") | Setup select | Wizard sets `Type`. **`ActivityGroup` only here.** |
| Default channel and station | `DefaultChannel`, `DefaultStationName`, `DefaultStation` | Setup text boxes | **Only here** |
| Icon on the remote | `ImageKey`, `BaseImageUri`; `POST /api/activity-icon` | Glyph/colour picker, upload, remove | **Only here** (web). Android has its own. |
| Roles | `Roles[]`: `__type` (8 types), `DeviceId-`, `SelectedInput`, `PowerOnOrder`, `PowerOffOrder`, `NextDevicePowerOnDelay` | Setup role rows, add/remove | Wizard writes the same fields for its four role types and the power-only job. **Free choice of role type, a second role per device, and per-role delay are only here.** |
| Power order | `PowerOnOrder`, `PowerOffOrder` (numbers) | Two number boxes per role | Wizard (job order) |
| Start / end steps | `EnterActions[]`, `LeaveActions[]` (Command, Delay, held `Duration`, HA script, Bluetooth keyboard) | Advanced JSON only | Wizard "Start & end" step (#248). Unknown step types (channel, home control) are readable only here. |
| Bluetooth keyboard role and HID map | `KeyboardTextEntryActivityRole`, `16420Activity<ID>` map (#114) | Created automatically by `reconcile` | Wizard creates them on its own save |
| Button maps per surface | `ActivityButtonMap` for 16414, 16417, 1642x, 16420: `Buttons[].ButtonAction / ButtonLongPressAction / ButtonDoublePressAction` | Buttons tab: surface select and one field per press type | Wizard owns 16414 hard keys. Touch editor owns 16417 soft keys and gestures. **Companion (1642x) and 16420 maps are only here.** |
| Long press (#248) | `ButtonLongPressAction`, `EventType 2` | Same fields | Touch editor, wizard (hold) |
| Sequence on a press (#547) | `ButtonSequenceAction`, `Sequences[]` per map | Field lists the map's sequences and carries a sibling's (#201) | Touch editor and Sequences tab create and edit sequences. Assigning a sequence to any key of any surface is only here. |
| Hard-key mirror to Touch | 16414 edit copied into 16417 | Automatic (`mirrorHardKeyToTouch`) | Touch editor edits 16417 directly |
| Clear a surface | all actions on one map set null | "Clear this surface" | **Only here** |
| Control groups | `ActivityFunctionMap.FunctionGroups` | Raw JSON, plus auto-compose from roles | **Only here** (no UI for groups) |
| Activity order | `ActivityOrder` | Roster up/down | Activities list |
| Run, power off | `POST /api/activity-run` | Roster and hero buttons | Remote tab, Activities list |
| Duplicate | clones Activity, maps, FunctionMap with fresh ids | Save bar | **Only here** |
| Delete | removes the three slices and clears shortcuts | Save bar | Activities list (`deleteActivityGraph`) |
| New blank activity | `createActivity(false)` | Button `#activityNew` exists only in the legacy page template. The shell template (`activities.js`) has no such button. | Wizard |
| Save | `POST /api/activity-save` with the three lists | "Save to hub" | Wizard, Touch editor, activity buttons, `map-save.js`, devices |
| Save & refresh remote | `syncRemote: true` | Save bar | **Only here** |
| Refresh remote locally | `POST /api/activity-sync` | Roster | **Only here** |
| Raw JSON | Activity object, the activity's maps, its FunctionMap | Three textareas, "Apply JSON to working copy" | **Only here** |
| Exports | `/export/activities|maps|functions` | Links | Backup page |

Two things worth stating: the editor has 129 functions in one closure, and about 60 of them are graph repair and validation, not editing.

## 4. Audit A2: rules

`validateGraph()` (editor, throws on the first error) and `reconcileActivityMaps()` (editor, repairs on load and again on Save) against the hub's `validate_resource_json` (C) and `validateGraph()` in `payload/activity/codexactivity.lua:443`.

### 4.1 Validation rules

"Hub" = the same condition is enforced by `codexactivity.lua`. "Editor only" = the hub accepts the data.

| Rule (editor `validateGraph`) | Protects against | Hub enforces | Verdict |
|---|---|---|---|
| Activity id numeric, unique | Corrupt ids | yes | duplicated, keep |
| Activity name non-empty and **unique, case-insensitive** | Two identical rows in the list | **no** | **Wrong as a blocker.** `codexactivity.lua` has no name rule (read, not run on a hub). The sim accepted a config I seeded with "Music" and "music", and the editor then refused every Save from any activity. Make it a warning. |
| `Roles` is an array | Engine crash | yes | duplicated |
| Role device exists | Dead role | yes | duplicated, needs confirm-to-remove (#565) |
| Role `SelectedInput` exists on device | Input step that cannot run | no | **Editor only.** Imported Logitech data can carry names such as `D.IN` the device no longer lists (reproduced on the fixture). Blocks Save with a message in the far notice. Should be a per-row warning with "Keep / Clear". |
| Bluetooth keyboard device needs `KeyboardTextEntryActivityRole`; exactly one 16420 map per such activity, none otherwise (#114) | Remote cannot type | no | editor only, correct, but a repair not a blocker |
| Map references existing activity or `-1` | Orphan map | yes | duplicated |
| `ButtonMapIdentifier` ends in `Activity<id>` and matches `ActivityId-` | Remote loads the wrong map | no | editor only, correct |
| Map has a surface key; one map per surface per activity; every activity has every surface seen on any activity | Remote shows no screen (#86) | no | editor only, correct, but total-surface rule is a repair |
| Map `DeviceId-` exists | Dead map | yes | duplicated |
| Activity map has positive `ButtonMapId-`; ids unique | Remote does not transmit | no | editor only, correct |
| Map identifiers unique | Collisions | no | editor only |
| Menu name `Activity.<id>` matches map | Wrong menu target | no | editor only |
| Activity-map `ButtonId` positive and unique | Remote does not transmit (#193) | no | editor only. **Was wrongly applied to every map type in #178/#193**, fixed by scoping to activity maps. |
| `ButtonState` is 0 or 1 | Disabled keys | no | editor only |
| Hard/gesture button has `ButtonKey` | Firmware cannot dispatch | yes | duplicated |
| Soft button has `MenuItem.IndexInMenu` | Remote screen | yes | duplicated |
| Duplicate `IndexInMenu` in one activity map | Buttons shadow each other | yes (with baseline allowance for Logitech data, #178) | **Not in the editor.** The editor lets the user create one; the hub rejects it after a 20 s wait. |
| Activity button must have at least one action | Wedges the paired remote | no | editor only, correct |
| Action device exists; action activity exists | Dead action | yes | duplicated |
| Sequence action's `SequenceId` exists in its own map | Hub refuses save (#201) | yes | duplicated, plus a carry-over repair |
| Sequence steps: type known, delay has numeric `Duration`, command step device exists | Stock reader throws | yes | **Not in the editor** |
| Function map: activity exists, one per activity, device exists, `FunctionGroups` array | Control groups broken | yes | duplicated |
| `UIModeName` ends with its activity id | Wrong group set | no | editor only |
| Map `__type` is Activity/Device/Root; buttons are Soft/Hard/Gesture | Stock reader throws | yes | **Not in the editor** |

Other findings:

- `validateGraph()` calls `normalizeOrders()` at the end. A validator that mutates `ActivityOrder` hides edits.
- The editor has no rule for payload size. The C route caps the body at `MAX_REQUEST_BODY` = 1 MiB. A Hub 1 backup (`hub1-backup-pre-2.5-smoke`) has a 284 KB MapList, so there is headroom, but a large imported setup could hit a bare 413.
- The wizard runs none of these rules. It builds a graph and lets the hub validate. That asymmetry is central to #560.

### 4.2 Repair rules (`reconcileActivityMaps`, run on every load and again on Save)

On load it removes maps of deleted activities, clears shortcuts to missing activities, renumbers map identifiers, backfills missing surface ids, creates missing surface maps by cloning a template from another activity, routes missing actions from sibling maps or device maps, creates keyboard roles and HID maps, drops action-less activity buttons, issues new ids, repairs dangling sequences, and adds a missing FunctionMap. Its notice is one 600-character sentence of counts (reproduced: "removed 2 stale button maps, cleared 1 stale activity shortcut, … routed 63 missing remote actions …"). It marks the page dirty before the user has touched anything.

Problems:

1. It rewrites activities the user is not editing, then Save posts all of it.
2. It cannot be previewed or declined. "Review and save this repair" is the only choice.
3. #565 had to special-case it to stop deleting references to missing devices.
4. The wizard re-implements about half of it (`ensureRootMaps`, surface totality, HID maps, "matching the advanced editor's reconcile/validate contract" in `wizard-model.js:18`). The two copies already differ (for example the wizard preserves 16417 buttons byte-for-byte; reconcile prunes them).

### 4.3 Hub-side rules the editor must not duplicate

Revision compare (409), request body cap, resource JSON shape, the full `validateGraph()` above, a single writer lock, engine reload with rollback. These stay in the hub and the editor treats their error text as the truth.

## 5. Audit A3: bug root causes

| Issue | Symptom | Cause in the editor's structure | Fix that shipped |
|---|---|---|---|
| #560 (open) | Save does nothing | Validation failures print only in `#activityNotice`; no POST so no hub log. See section 6. | #565 (a different cause, missing devices) |
| #547 | Sequence shows as "Unavailable device — saved command", dropdown empty | Field label derived from a command catalog only. Every action type except command fell through to "Unavailable". The datalist offered only commands. | #556 |
| #546 | Text cut off in many places | Three CSS layers on one DOM: vendor light theme (`activity-ui.css`), shell overrides with `!important` (`activity-overrides.css`), and a generic pill `button` rule in `app.css` that sets `white-space: nowrap`. Fixed-width columns and inputs. Long values hidden behind `<input>` width. | #556 patched one selector and added a text echo under the field |
| #201 | "Button references missing sequence" | Cloning a map to a new surface copied actions but not the per-map `Sequences`. The invariant "sequences live in their own map" existed only in the hub. | #206 (per `USER_PAIN_POINTS_ANALYSIS.md`, marked unconfirmed) |
| #178 | Save loop, "button without positive ButtonId" | Editor rule applied to every map type, the hub allows `ButtonId 0` in device maps. Separately, hub rejected a pre-existing duplicate slot. Rules drifted in both directions. | #184 |
| #193 | Same ButtonId error after JSON edit | Same rule scope bug. JSON was the only way to edit start/end steps, so users hit it. | #184 |
| #86 | Imported activities need one re-save; Companion duplicate-map error; null surface ids | Editor identified maps by internal surface ids, the hub by `ButtonMapIdentifier` prefix. Template clone could copy nulls. | #146, #81 |
| #189, #214 | "How do I change start steps" | Feature gap: start/end steps editable only as raw JSON. | wizard (#248) |
| #293 | "Can't change power order" | Discoverability: only in the Setup tab as two number boxes with no explanation. | closed as answered |
| #114 | Bluetooth keyboard in activities | Needs role, HID map and 16420 identifier rules, implemented as load-time side effects. | #122 and follow-ups |
| #248 | Hold digit on start | Held-step `Duration` is only in JSON in this editor. | wizard step editor |

Structural causes that recur:

1. **Own copy of state.** The vendor script keeps `state.config` fetched separately from `hub.state.config` (the shell's copy). The wizard saves from `hub.state.config` and rebases once on 409 (`saveDraftWithRebase`). The editor saves from its own copy and on 409 tells the user to reload, which discards their edits.
2. **Global singleton bound once.** `bindUi()` runs at script load. Re-entering the view clicks a hidden refresh button (`triggerVendorReload`). The `beforeunload` guard stays bound after the view hides. The first-load check looks for `hash === "activities"` or `#view-activities.active`, but the route is `#editor`.
3. **Load-time mutation** (section 4.2).
4. **Result reporting far from the action.** Seven different message paths (`markNotice`, `setSaveState`, `confirm`, silent return, etc.).
5. **Whole-graph save** from a repaired whole-graph copy.
6. **Three CSS layers** (above).
7. **Derived labels from lookups that can miss** (#547).
8. **Unapplied buffers.** The three JSON textareas hold text the model does not know about until a separate button is pressed.

## 6. #560 findings

### 6.1 What was run

| Environment | Steps | Result |
|---|---|---|
| rc3 sim, stock fixture, browser | `#editor`, edit name, scroll to Save, click | No POST. `Activity “Shield Edited” references unavailable device 78760839.` in `#activityNotice` only. Notice top at y=306, Save button at y=1,487, page 1,588 px tall at 800 px viewport. `scrollY` unchanged. Save bar still reads "Unsaved changes on this page". This is the #565 case. |
| rc3 sim, fixture with all devices present | same | POST 200, save works. |
| rc3 sim, same fixture, role input `D.IN` not on device | same | No POST. `input “D.IN” is not available on device 66690268.` in the far notice only. |
| rc3 sim, two activities named "Music" and "music" (seeded through the sim's API, which accepted it; the real hub's Lua has no name rule) | same | No POST. `Activity name “Music” is duplicated.` in the far notice only. |
| rc3 sim, another writer saves first | same | 409. Message in far notice only. User's edits stay, only "Reload" is offered (discards them). |
| rc3 sim, hub applies the save but the reply is lost (504) | same | "Save failed: Request timed out" while the hub **has** the new name. Reload then shows the edit. |
| rc3 sim, slow hub (9–12 s reply) | same | While saving, Save is disabled and the save bar still says "Unsaved changes on this page". The only progress text is in the far notice. |
| rc3 sim, edits in the Advanced JSON textarea, Save without "Apply" | same | POST 200. The textarea edit is silently ignored (the hub keeps the old name). Save bar then says "Hub resources match this editor" and the textarea snaps back. This **is** a silent loss path. |
| rc3 sim, routes `#editor`, `#activities → #editor`, `#wizard/<id> → #editor` | edit and Save | Save works on each. Boot check and re-entry are fine. |
| rc3 sim, re-enter `#editor` after leaving with unsaved edits | | A `confirm()` "Discard unsaved activity edits and reload from the Hub?" appears with no way to keep them (`onShow` clicks the refresh button). The edits are gone either way. |
| **rc3 desktop app 2.6.0-rc3 (arm64)** against the rc3 sim | `#editor`, edit, Save | POST 200, hub updated, **no CSP violations**, no dialog problems. Notice off-screen (808 px window). |
| `main` (`401d9412`) sim | same probes | Failures now also print in the save bar next to the buttons (#565). Duplicate-name and `D.IN` cases show up there. The JSON-textarea loss and the lost-reply case are unchanged. |

### 6.2 Leads from the brief

| Lead | Result |
|---|---|
| `saveActivities()` silent return on null `state.config` | The line exists (rc3 `activity-ui.js:2425`). I could not make the editor visible with a null config: `loadActivities()` catches a failed read, sets `state.config = null` and calls `renderAll()`, which hides the editor panel (`renderEditor` toggles `hidden` when there is no activity). **Not the cause** unless the editor is visible during a re-load that failed. Only #565 turned the line into a message. |
| Unapplied Advanced JSON edits | Confirmed as a silent-loss path (table above). Fits "changes made in the advanced editor … not saved". Does not explain "saving in the basic editor saves them". |
| Off-screen `#activityNotice` | Confirmed on rc3: every Save failure and the success message are 1,000+ px above the button. |
| Desktop CSP and dialogs | Ruled out for the plain Save path (desktop app test above). |
| Basic editor vs advanced editor | The wizard never runs `validateGraph()`. Any editor-only rule that fails blocks Advanced and not the wizard. |

### 6.3 Conclusion

The cause is **not established with certainty** because I do not have his data. The most consistent explanation with what he wrote ("all devices present", "no reason at the top of the page", "basic editor saves"):

1. A `validateGraph()` rule that the hub does not enforce (duplicate activity name, or a role input name the device does not list) fails.
2. Save returns before the POST, so the hub log is empty.
3. The message is in `#activityNotice`, above the fold.
4. The wizard saves the same activity because it skips those rules.

"The basic editor saved my advanced edits" fits one more path: his Advanced Save **worked** (success text is also only in the far notice, and the save-bar text changes by one line), and the basic editor then showed the saved values. I cannot tell the two apart without his answers.

Not ruled out: another editor-only rule I did not exercise.

### 6.4 Small, safe fix (described, not applied)

For the existing editor, rc4-sized:

1. After any Save click, scroll the save bar status into view and show state **in the save bar**: "Saving… can take 20 seconds on a 64 MB hub", then "Saved at 14:02" or the error. (#565 already shows errors there.)
2. After a failed or timed-out Save, re-read the config and compare the selected activity's slices with the draft. If they match, say "Saved (the hub was slow to answer)". `map-save.js` already does this for maps.
3. On Save, if the Advanced JSON tab's text differs from the working copy, either apply it first or show "You have unapplied JSON edits" and stop. Never post past them.
4. Demote duplicate activity name to a warning that does not block.

About 60 lines in `activity-ui.js`, one test file, one repin. It needs no hub change.

### 6.5 Questions to settle it (draft, not posted)

> Thanks for the report. To find which check is stopping the save, could you tell me:
> 1. In the Advanced editor, which tab did you edit on (Devices & inputs, Remote buttons, or Advanced JSON)? If Advanced JSON, did you press "Apply JSON to working copy" before Save?
> 2. After pressing Save to hub, scroll to the top of the page. Is there a red or green box under the "Now running" banner, and what does it say? A screenshot of the whole page would help.
> 3. Do you have two activities whose names differ only by capital letters, or an activity with an input selected (for example "HDMI 2") on a device that no longer lists it?
> 4. After pressing Save in the Advanced editor, does "Reload from hub" show your change, or is it gone?
> 5. Which window size is the desktop app at? (The messages sit above the Save button, so they can be off-screen on a short window.)

## 7. Usage: which features matter

From issues and guides, in order of real use:

1. **Raw start/end step editing** (#189, #193, #214, #248). Four closed issues. The owner pointed users at Advanced JSON each time. Wizard's guided step editor now covers common cases, not channel or home-control steps.
2. **Per-key button assignment on every surface incl. sequences** (#547, #548, #546, #86, #201). This is the editor's largest unique value.
3. **Power order and delays** (#293). Answered with the Setup tab.
4. **Save and recover imported Logitech data** (#86, #178, #193, #201). Imported graphs are why the auto-repair exists.
5. **Bluetooth keyboard roles** (#114).
6. Icon, default channel, duplicate, Save & refresh remote: no issue mentions them. They matter least. The guide (`docs/ACTIVITIES_GUIDE.md:402`) describes the editor as for "raw surface-specific assignments" and JSON, and says "most people should use the guided setup". `MELODIOUS_WEB_UI.md` lists it as one view.

Implication: the rebuild must make 1 and 2 pleasant and safe. It need not give every field its own control.

## 8. Design

### 8.1 Scope and what stays

- Only the `#editor` route and its assets change. The Activities list, wizard, Touch editor, `activity-buttons.js`, `map-save.js` and devices keep their code.
- The new model reuses read-only helpers from other modules (for example `parseActivityActions` from `wizard-model.js`, `createAllocator` ids, `sequence-model.js`) by importing them. It does not change them.
- A shared graph model for all screens is a **later** step, proposed in section 11, only after the owner agrees.

### 8.2 Architecture

```
js/views/advanced-editor.js         view: DOM, events, inline messages (no graph logic)
js/views/advanced-editor-model.js   pure: draft, ops, dirty, payload, rebase, save result
js/views/advanced-editor-rules.js   pure: rules table, repairs, repair plans
js/views/advanced-editor-json.js    pure: expert JSON view <-> draft mapping
```

Same layout as `touch-model.js` + `touch-screen.js` and `wizard-model.js` + `wizard.js`. No globals. `createAdvancedEditorView(section)` returns `{ onShow, onHide, confirmLeave }` like the other views. `confirmLeave` is already supported by `app.js` (`route()` awaits it), so leaving with unsaved edits asks once with Keep / Discard.

**Single source of truth.** The model holds:

- `base`: the hub config as read at open (`hub.state.config` snapshot with its `revision`).
- `draft`: a deep clone of the selected activity's slices only: the Activity object, its ActivityButtonMaps, its ActivityFunctionMap.
- `ui`: selection, tab, surface. Not graph data.

Nothing else holds graph data. The view renders from `draft` and writes through `model.apply(op)`.

**How edits apply.** Every control commits on `input` (text, numbers) or `change` (selects) by calling `model.apply({ path, value })`. Operations set a JSON path on the cloned draft, so unknown fields survive. There is no buffer between the control and the model. Raw JSON follows the same rule (section 8.5), so there is no "unapplied" state that Save could miss. The view never re-renders the control being typed in; it patches by key so focus and caret stay put.

**Dirty state** is derived: `dirty = draft differs from base` using a per-slice version counter bumped by `apply` and reset by save, compared with a cheap canonical hash when the counter says "maybe". Not a flag set by 14 call sites.

**Save payload.** At save time the model:

1. Takes the **current** `hub.state.config` (not the snapshot taken at open).
2. If the selected activity's slices differ from `base` (someone else changed them), stops with a conflict result and shows what changed. Otherwise it continues, so a change to an unrelated activity or map no longer causes a 409 loop (this is what `saveDraftWithRebase` does).
3. Replaces only the selected activity's three slices in clones of the current three lists.
4. Runs the rules on that result.
5. Refuses to post a body over 900 KB (hub cap is 1 MiB), saying why.
6. POSTs with the fresh revision.

Because other activities are carried through unchanged, the payload no longer contains the load-time repair of the whole graph.

**Repairs become explicit.** `reconcileActivityMaps()` is split into named repairs in `advanced-editor-rules.js`. Each repair returns `{ id, label, scope, apply(draft) , preview }`. Opening an activity changes nothing. The editor lists "3 things can be repaired" for the selected activity with a one-line description each and a "Fix all" button. A repair required by a **hub-enforced** rule is offered inline at the field (section 8.3). A whole-graph check ("Check all activities") is a separate button that reports and offers per-activity repair, and is the only place other activities are touched, always after a list-and-confirm. This keeps the #565 principle: removal of references only through a confirmed list.

### 8.3 Validation surface

`advanced-editor-rules.js` is one table:

```js
{ id, severity: "error"|"warn", enforcedByHub: bool, scope: (draft)=>[{ path, tab, activityId }],
  message(ctx), fix?: { label, apply, confirm? } }
```

- Issues render **at the field** (a red border and one sentence under it) and as a count in the save bar ("2 problems: go to first"). Warnings never block Save.
- Errors block Save only if `enforcedByHub` or if saving would wedge the remote (action-less activity button, missing ButtonId on activity maps). Editor-only integrity rules default to warnings with a fix button.
- Duplicate activity name: warning. Role input missing from device: warning with "Keep as saved / Clear". Duplicate `IndexInMenu` in an activity map: error (the hub rejects it, now caught before the 20 s wait). Missing device: error with the #565 list-and-confirm.
- Contract test (section 10): every rule marked `enforcedByHub` is run against `codexactivity.lua` under `luajit -joff`, the same harness `lua-revision-hash.test.mjs` uses, with a mutated fixture per rule. A rule is "enforced by hub" only if the Lua rejects the mutation, and every Lua rejection reason has a matching rule. This keeps the two from drifting again.

### 8.4 Save, conflict and error display

A status region next to the Save button (`role="status"`, `aria-live="polite"`) is the only place Save reports. States:

| State | Text |
|---|---|
| idle, clean | "Saved. Matches the hub." |
| idle, dirty | "Unsaved changes (3)" |
| blocked | "Can't save yet: 2 problems." with link to first |
| saving | "Saving… this can take 20 seconds on a 64 MB hub." with elapsed seconds, Save disabled |
| saved | "Saved 14:02. The hub reloaded its activity engine." |
| conflict | "Another change to this activity reached the hub first." with "Show differences", "Keep mine and review", "Use the hub's" |
| unknown (timeout, 504, no reply) | "No answer from the hub. Checking what it has…" then re-read and compare: "It did save" or "It did not save; your changes are still here" |
| error | the hub's message, in plain words, with "Copy details" |

The page also shows a snackbar for saved and error, since snackbars are how the other views report. Nothing is reported only above the fold. Every `save()` returns a typed result (`{ kind: "saved"|"blocked"|"conflict"|"unknown"|"error", ... }`) so no code path returns silently; a test asserts every branch sets a result.

### 8.5 UX per tab

Plain-language labels. One column on narrow widths, two on wide. Controls use the shell's existing form components and tokens, with **no** vendor stylesheet: one CSS file, `advanced-editor.css`, in `tokens.css` terms, no `!important`.

**Setup** (replaces "Devices & inputs")
- Name, "What it does" (the four kinds, with "Other (type 5, group 7)" when unknown), icon (reuse the existing glyph picker as a small sheet), default channel and station shown only when a channel role exists.
- "Devices in this activity": one row per device (not per role). Row: device name, what it does (chips from the role types: Picture, Volume, Channels, Playback, Keyboard, Turn on only), input, "Turn on step N, turn off step N" with up/down arrows instead of free numbers, wait after power-on in seconds with ± buttons. Rows reorder with arrows; numbers are renumbered by the model. "Add device" opens the device picker sheet.
- "When it starts" and "When it ends": read-only step lists parsed with `parseActivityActions`, each with "Edit in Start & end" (link to wizard step) and "Edit as JSON" (opens the expert view on that array). Steps the parser cannot read show as "Custom step kept as is".

**Buttons** (replaces "Remote buttons")
- Surface selector as chips ("Smart Control", "Touch screen", "Companion", "Keyboard") with the identifier in small type.
- One row per key: key name, then three values (Press, Hold, Double press), each a button showing its full text on as many lines as needed. Tapping opens the existing command/sequence picker sheet (`button-picker.js`) so the datalist "empty on focus" trick (#546-type bugs) goes away. A key with a sequence shows its name and "n steps".
- "Clear this surface" asks first and says how many keys.

**Control groups** (new, read-only first)
- Lists the groups the activity's FunctionMap carries and which device each comes from, with "Rebuild from roles" (the same compose function as today, now explicit) and "Edit as JSON".

**JSON (expert)** (section below)

**Save bar** is sticky, shows the status region, and holds Save, "Save & refresh remote", and a "More" menu (Run, Duplicate, Delete, Power everything off). Delete and Duplicate keep today's rules (a running activity cannot be deleted).

**Text-box fixes (#546-type).**
- No `<input>` that can truncate a value the user needs to read. Values that can be long (device names, command names, sequence names, station names) are shown as wrapped text in a button or a `textarea` that auto-grows (`field-sizing: content` with a `rows` fallback).
- No clearing on focus. Numbers use `inputmode="numeric"`, steppers and clamping on blur, never on keystroke.
- Re-render patches by key so typing never loses focus.
- A layout test at 320, 390, 768 and 1280 px that checks no element has `scrollWidth > clientWidth` for text controls.

### 8.6 Raw JSON: keep it, as an expert view

**Recommendation: keep.** Reason: four closed issues (#189, #193, #214, #248) were answered with "use Advanced JSON", and the data has fields no UI will cover soon (`Zones`, `Alternatives`, `StartScreen`, HA script steps, firmware fields). Dropping it would force a control for each field or remove the only escape hatch. The cost of keeping it was the unapplied-text hazard and a bad failure message, which the design removes.

Behaviour:

- Under "Expert" disclosure with one warning line. Three panes (Activity, Maps for this activity, Control groups) as today.
- Text is parsed on input (debounced 250 ms). **Valid** JSON is applied to the draft immediately through the same `apply` path (with the structural checks that `applyRawJson` does today: object type, same activity id, maps reference the activity). **Invalid** JSON shows the parse error with line and column under the pane, and Save is disabled with "Fix the JSON on the Expert tab first".
- Editing other tabs updates the panes (when not focused).
- "Format", "Copy", "Reset this pane to the hub's copy", and the three download links.
- "Apply JSON to working copy" disappears.

### 8.7 Compatibility

**Hub legacy fallback page.** `GET /` serves the shell (`main.c:58`). `render_page()` in `html_legacy.c` (1,292 lines, 218,452 bytes) is only returned by the POST form handlers in `routes_ir.c`, `routes_bt.c` and `routes_backup.c` (25 call sites). It still contains the old activity panel (`activity_panel()`, lines 388–451) and loads `/assets/activity-ui.js` on every page (`html_legacy.c:325`). It is already out of step with the script: it has no `#activityRemoveMissingSave` button, so on that page a Save blocked by missing devices (#565) has no way forward. **Recommendation: retire the activity panel and the script tag from the legacy page** and replace the panel with a link to `/#editor`. Keep the rest of the legacy page, because the form handlers still need it. Reason: a new ES-module editor cannot run in that page without a second build target, and the panel is unreachable from the shell anyway.

**Desktop bundling and CSP.** `bundle-shell.sh` copies `activity-ui.js` and `.css` and serves them at `/assets/activity-ui.*` (`scheme.js:159-168`). The CSP is `script-src 'self' 'sha256-…'` (one inline script), `style-src 'self' 'unsafe-inline'`, `img-src 'self' data:`. The rebuild adds **no inline script and no `blob:` or `eval`**. Images stay `data:` (the icon upload already reads a data URL). Dialogs: no native `confirm()`; the shell's `confirmDialog` and `openMenu` are used, which is what the desktop e2e already drives. Desktop e2e (`shell-e2e.mjs`, "Advanced editor Save works under the desktop CSP (#560)") is extended, not replaced.

**Pins and flash size (measured).**

| Asset | Raw bytes | Minified (bun) |
|---|---:|---:|
| `payload/web/activity-ui.js` | 131,606 | 67,434 |
| `payload/web/activity-ui.css` | 14,160 | 10,934 |
| `views/activities.js` (inside the shell bundle) | 10,332 | 9,153 |
| `css/activity-overrides.css` (inside the shell bundle) | 9,380 | 7,903 |
| **Editor total** | **165,478** | **95,424** |
| Shell bundle (for scale): `harmony-shell.js` / `.css` | 788,582 / 77,260 | already minified |
| `codex_webui` binary | 1,883,688 | |

`activity-ui.js` and `.css` are embedded **unminified** as C arrays (`activity_ui_assets.h`). So the current flash cost of the editor is about 165 KB raw. **Budget for the new editor: no more than 95,424 bytes minified**, which is smaller than today. The packaging step that produces the shell already runs bun; a second IIFE entry (`advanced-editor.js`) is built the same way and is served at the existing route names `/assets/activity-ui.js` and `/assets/activity-ui.css`. `main.c:64-66`, `assets.c`, `desktop/src/scheme.js`, `desktop/scripts/bundle-shell.sh` and their tests keep working with no change beyond file content. The repin is `tools/repin.sh codex_webui` as for every webui change. The lazy load stays, so the shell bundle does not grow.

**32 MB hubs.**

- Hub memory: assets are read-only data in the binary, streamed, so a smaller asset helps, and the editor is not resident on the hub.
- Hub save path: the handler holds three resource copies plus the request body. The 1 MiB cap and the ~20 s engine reload are the real limits. The editor checks body size before posting and never double-submits.
- Browser: three copies of the config at most (hub state, base, draft slices), each under 1 MB on real data (that backup: ActivityList 5 KB, MapList 284 KB, FunctionList 32 KB). The current editor re-stringifies all of an activity's maps into three textareas on every render, even when the JSON tab is hidden. The new one renders the JSON panes only when the Expert section is open.

### 8.8 Data safety rules

| The editor must never… | Enforced by | Tested by |
|---|---|---|
| Remove a reference (role, map, action, function) without a confirmed list (#565) | Only `removeReferences(plan)` can drop them, and only the confirm button calls it. Repairs never delete. | Property test: every other `apply` and repair leaves the reference multiset equal. UI test: cancel leaves payload bytes equal. |
| Save a half-loaded config | `model.status` is `ready` only after config, devices and revision are present; `save()` returns `{kind:"error"}` otherwise, never returns void. | Test with null config, missing `revision`, loading flag. |
| Return silently from Save | `save()` always returns a typed result; the view renders every kind. | Table test over every branch; lint rule banning bare `return` in `save`. |
| Post past unapplied or invalid text | No unapplied state exists. Invalid JSON disables Save. | Test: type invalid JSON, Save disabled and reason shown; valid JSON appears in payload without a second click. |
| Post a stale revision or overwrite another writer's change to the same activity | Payload built from the fresh hub config; slice compare against base; conflict result. | Sim test with a second writer (as in `probe` runs above). |
| Touch other activities on open or save | Open is read-only. Save replaces only the selected slices (and order, when reordered). | Test: payload deep-equals fresh config for every other activity and map, with and without edits. |
| Drop unknown fields | Path-set edits on clones; no object rebuilt from a template. | Test: open and Save with no edit gives a byte-identical payload (as #548 did for keys). |
| Write an action-less button into an activity map | Rule `activity-button-no-action` is an error with a fix. | Ported from `issue250-auto-repair`. |
| Mint a colliding id | Single allocator with the Logitech floors and the existing ceiling. | Ported from `issue86-map-identity`. |
| Send a body over the hub's cap | Size check before POST. | Test with a generated large map list. |
| Discard unsaved edits without asking | `confirmLeave`, reload and conflict all go through one dialog with Keep / Discard. | e2e: leave and return keeps the draft when Keep is chosen. |
| Delete the running activity | Kept from today. | Ported. |

## 9. Tests

### 9.1 A regression test for every bug in section 5

| Bug | Test (new file under `tools/webui-sim/test/advanced-editor-*.test.mjs`) |
|---|---|
| #560 missing device | list-and-confirm; cancel changes nothing (port of `issue560-save-unavailable-device`) |
| #560 far-away message | e2e: after a failing Save the failure text is inside the viewport and next to Save at 390 px and 1280 px |
| #560 unapplied JSON | typing valid JSON changes the payload without another click; invalid disables Save |
| #560 lost reply | stub 504 after the hub applied; result is `saved` after the re-read |
| #560 duplicate name / missing input | warnings, Save still goes through; payload equals the draft |
| #547 | sequence shown by name, assignable from the picker (port of `issue547`) |
| #546 | width test at four viewports for no clipped text controls; long names wrap |
| #201 | carrying sequences into a new surface map (port of `issue201`) |
| #178, #193 | `ButtonId` rule scoped to activity maps; device maps with `ButtonId 0` pass (port) |
| #86 | surface identity by `ButtonMapIdentifier` prefix; null surface ids repaired on request (port of `issue86-*`) |
| #189, #214, #248 | JSON expert round-trips `EnterActions` with a held command; invalid shows the error with line and column |
| #293 | power order arrows renumber consistently |
| #114 | Bluetooth keyboard device adds role and HID map as an offered repair, validated by the rules table |
| Re-entry (section 6.1) | leave with edits, Keep restores them; Discard clears |

### 9.2 Unit tests

The model and rules are pure and import directly (no `vm` context): ops, dirty derivation, payload building, rebase, size check, each rule and repair, the id allocator. This replaces the `vm.runInContext(readFileSync(".../activity-ui.js"))` harness that seven tests use today.

### 9.3 E2E

- Sim browser flows: open, edit name, Save; blocked Save shows inline error; 409 conflict dialog; slow Save status; edit on Buttons and Save; JSON edit applies; keyboard-only path.
- Desktop CSP harness: extend the existing `shell-e2e.mjs` case to the new editor (route `#editor-beta`, then `#editor`), assert no CSP violations, no `confirm()`.
- Contract test against `codexactivity.lua` (section 8.3).

### 9.4 Hub 1 checks for the build phase

Read-only except one throwaway duplicate. Back up ActivityList, MapList, FunctionList first (as `hub1-*` folders do). Then:

1. Compare served `/assets/activity-ui.js` size and hash with the repo.
2. Open the editor on the real data; confirm opening writes nothing (revision unchanged).
3. Duplicate an activity, rename the copy, change a key and one role order, Save: record the elapsed time, the hub log, that the revision moved once, and that the paired remote still works with the original activity.
4. Run a Save with a forced conflict (second tab) and confirm the dialog.
5. Delete the copy. Confirm the original three lists match the backup byte for byte.
6. No installs and no rollbacks. The final repin and install go through the normal rc process.

## 10. Phases and size

Each step ships on its own. Estimates are working days for one person with the existing test harnesses, not elapsed calendar time.

| Step | Content | Estimate | Switch | Realistic for rc4? |
|---|---|---:|---|---|
| 0 | Save feedback on the **existing** editor: status in the save bar, scroll into view, lost-reply re-read, unapplied-JSON guard, duplicate-name warning (section 6.4). Repin. | 0.5 | none | **Yes** |
| 1 | `advanced-editor-rules.js` and `-model.js` with unit tests and the Lua contract test. No UI. Dead code until step 2. | 4 | none | No (adds nothing users see; a repin for no benefit) |
| 2 | New view skeleton, Setup tab, save bar and status, at `#editor-beta` (link "Try the new editor" in the old header). Old editor untouched. | 3 | route only | No |
| 3 | Buttons tab with picker sheet, sequences, surface chips | 3 | `#editor-beta` | No |
| 4 | Expert JSON view, Start & end read-only lists, Control groups tab | 2 | `#editor-beta` | No |
| 5 | e2e, desktop CSP case, layout tests, Hub 1 checks | 2 | — | No |
| 6 | Make `#editor` the new editor; remove vendor files, `activities.js` template, overrides CSS, `activity-ui.*` tests; retire legacy activity panel; repin; size check ≤ 95,424 B | 1.5 | default flips | No |
| 7 | (Later) point wizard and others at the shared model | owner decides | | No |

Total steps 0–6: about **16 days**. Honest range 12–22: the Buttons tab (many surface shapes) and the Lua contract test are where the estimate is least reliable.

**rc4: step 0 only.** Steps 1–5 as an opt-in beta in rc5. Step 6 after one release of use with no editor bug reports.

## 11. Risks and open questions

1. **Retire the legacy page's activity panel?** Recommend yes. It is unreachable from the shell, already lacks the #565 button, and cannot host an ES-module editor.
2. **Keep raw JSON?** Recommend yes, as an expert view with live apply (section 8.6).
3. **Stop auto-repairing on load?** Recommend yes: explicit, per-activity repairs. Risk: imported Logitech activities that today get repaired silently (#86) will show a "repairs available" banner instead. Mitigate by running the same repairs automatically when the user presses Save on that activity and listing what changed in the saved message.
4. **Save scope: one activity's slices on top of the fresh hub config, or the whole graph?** Recommend one activity. It removes most 409s and stops unrelated rewrites. Risk: a repair that spans activities (surface totality) needs the "Check all activities" button.
5. **Duplicate activity names:** warn, not block. The hub accepts them. Is that the owner's intent?
6. **Version in rc4:** step 0 only, which means #560 may remain open in rc4 if my guess is wrong. Recommend asking the reporter the section 6.5 questions now.
7. **Rule drift with Android** (`ActivityGraphBuilder.kt` has its own builder) and the wizard (`wizard-model.js` repeats about half of reconcile). The contract test covers the hub only. Recommend step 7 (shared model) as a separate decision after step 6.
8. **Hub body cap.** A save above 1 MiB gets a bare 413 from every screen today. The new editor checks first. Raising `MAX_REQUEST_BODY` is a hub change and out of scope; flag it.
9. **Bun build for a second IIFE entry.** The packaging script is deterministic and asserted by `harmony_shell_smoke.mjs`; adding an entry needs that smoke updated. Low risk, listed so the estimate for step 6 is read correctly.

## 12. As built (after the adversarial review)

The build followed the review (`reviews/ADVANCED_EDITOR_ADVERSARIAL_REVIEW.md`)
and the owner's decisions, which override sections 6 to 11 here.

**Files.** `js/views/advanced-editor.js` (view), `advanced-editor-model.js`
(draft, save, rebase, edits), `advanced-editor-rules.js` (rules and fixes),
`advanced-editor-json.js` (expert panes), `css/advanced-editor.css`.

**One editor (B1).** `#editor` is the new editor; there is no
`#editor-classic` and no `#editor-beta`. `app.js` loads it with `import()`,
which bun inlines into `harmony-shell.js`, so there is no new `/assets/`
route. Removed: `views/activities.js`, `css/activity-overrides.css`,
`public/vendor/activity-ui.*` and the vendor token aliases. Size:
`bun tools/advanced_editor_size.mjs`, budget 95,424 B minified.

**Legacy page untouched (B5, M4).** `html_legacy.c`, `payload/web/activity-ui.*`
and the `/assets/activity-ui.*` routes stay, for the legacy form-result page
only. `tools/hub-emu/qa.mjs` still finds its markers.

**New blank activity** is not in the new editor: new activities come from
Activity setup (`#wizard`) or **Duplicate**.

**Names (B4).** An empty name, or one another activity has in any case,
blocks Save with **Rename**. Duplicate names the copy "Name (2)", "(3)" and
so on. (Replaces §6.4 item 4 and §8.3's "warning".)

**Nothing repaired on open (B3).** Every rule that would break a paired
remote blocks Save, with **Fix and save**, which lists each change and asks
first, and says when a change is in another activity: map or button without
an id (#178, #193), `ButtonState` not 1, a map naming another activity or
missing remote/surface ids (#86), a remote with no map for this activity, a
Bluetooth keyboard device without its job or 16420 map (#114), a missing or
duplicate control-group map, a button with no action, a sequence press its
map can't resolve (#201), orphan maps, shortcuts to deleted activities, and
references to missing devices (#565). A fix that clears an action also
removes activity-map buttons left with none. `backfillActivityButtonMaps`
(routing actions from sibling and device maps) is not offered. Warnings that
don't block: a role input the device doesn't list, a control-group map that
names another activity.

**Save and rebase (B2).** The draft holds the activity's three slices.
Save reads the hub first (`refreshConfig`), stops with a conflict if this
activity changed, issues every id the activity didn't have when opened
against the config it saves onto, and on a 409 calls `reloadConfig()`,
re-checks and retries once. After a save it reloads and resets the base.
Delete and reorder save the whole graph on their own, on a freshly read
config, with the same retry; Delete lists the shortcuts it clears.

**Busy and slow (M3).** A plain-text 503 with `Retry-After`, the writer
lock's JSON 503 and the reload's 500 `rolledBack` are "The hub is busy; try
again in N seconds", edits kept. No answer (504, 499, 502, lost connection)
is judged like `map-save.js`: saved, unchanged or changed by another client;
never sent again. The desktop proxy waits 150 s (`scheme.js`).

**Data safety (B5).** Save flushes the JSON panes first; an invalid or
focused pane is never redrawn from the draft. The view sets `data-dirty` on
its section and `desktop/src/preload.js` uses it, so picker sheets and
dialogs count.

**Contract test (M2).** `tools/webui-sim/test/advanced-editor-contract.test.mjs`
runs `tools/touch-validator/codexactivity-contract-run.lua` (the harness of
`codexactivity-validate-test.lua`, 5th argument passed). It checks that
`LUA_CONTRACT` has one entry per `return nil` in `validateGraph()`, in order
(38), that each has a negative case the Lua rejects with its words and the
editor's rule catches, and the same for the 8 refusals in
`commitActivityResources()`.

Checks made before the Lua, which the editor does not mirror: the C route
(`routes_activities.c:633`) refuses a body without the three lists or with
lists that aren't JSON objects (`validate_resource_json`), and a body over
`MAX_REQUEST_BODY` (1 MiB; the editor stops at 900 KB). Rules of Logitech's
stock reader that the hub doesn't check and the editor does: one map per
remote per activity named `<EquadID>Activity<id>` with its remote and
surface ids (#86), ids on activity maps and buttons and `ButtonState` 1
(#193), the 16420 keyboard map with the keyboard job (#114).
