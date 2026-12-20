"use strict";

const { contextBridge, ipcRenderer } = require("electron");

async function invokeCatalog(channel, args) {
  try {
    return await (args === undefined
      ? ipcRenderer.invoke(channel)
      : ipcRenderer.invoke(channel, args));
  } catch (err) {
    const raw = String(err?.message || err || "Catalog request failed");
    const clean = raw
      .replace(
        /^Error invoking remote method '[^']+':\s*(?:[A-Za-z0-9_]*Error:\s*)?/,
        ""
      )
      .trim();
    throw new Error(clean || "Catalog request failed");
  }
}

// Desktop-only unsaved-editor detection for hub switching. Moving between
// views already has its own confirmLeave guard; this covers switching to
// another hub, which reloads the shell. An edit counts as unsaved while its
// view still offers a Save button, or while a draft route is open.
let hubDirty = false;
const HUB_SAVE_SELECTOR =
  '[data-act="save"]:not([disabled]), [data-focus="save"]:not([disabled]), form button[type="submit"]:not([disabled])';
const HUB_DRAFT_ROUTES = ["#wizard", "#editor"];

function isConnectPage() {
  try {
    return Boolean(typeof document !== "undefined" && document.getElementById("connectRoot"));
  } catch {
    return false;
  }
}

function markHubDirty(event) {
  if (isConnectPage()) return;
  const target = event?.target;
  if (!target || typeof target.closest !== "function") return;
  if (target.closest("#hubSwitcher")) return;
  if (target.closest('[data-act="save"], [data-focus="save"], button[type="submit"]')) return;
  if (target.closest("main") || target.closest("#main")) hubDirty = true;
}

function hasUnsavedHubEdits() {
  try {
    if (typeof document === "undefined" || isConnectPage()) return false;
    // A view that tracks its own draft says so (the advanced editor): that
    // also counts edits made in sheets and dialogs outside <main>.
    const view = document.querySelector(".view.active[data-dirty]");
    if (view) return view.dataset.dirty === "true";
    if (!hubDirty) return false;
    if (document.querySelector(HUB_SAVE_SELECTOR)) return true;
    const hash = String(window.location?.hash || "");
    return HUB_DRAFT_ROUTES.some((r) => hash === r || hash.startsWith(`${r}/`));
  } catch {
    return false;
  }
}

if (typeof window !== "undefined" && window.location?.protocol === "melodious:") {
  window.addEventListener("input", markHubDirty, true);
  window.addEventListener("change", markHubDirty, true);
  window.addEventListener("hashchange", () => {
    hubDirty = false;
  });
}

/* -- Hub switcher (desktop shell only) --------------------------------------
 * Injected into the shell header from the preload script, so the hub-served
 * web app itself stays unchanged. Hidden on the connect page and in E2E. */
const HUB_SWITCHER_CSS = `
#hubSwitcher{position:fixed;top:calc(env(safe-area-inset-top, 0px) + 8px);right:12px;z-index:60;font:inherit}
#hubSwitcher.mhs-below-appbar{top:calc(env(safe-area-inset-top, 0px) + var(--appbar-h, 64px) + 8px)}
.mhs-pill{display:inline-flex;align-items:center;gap:8px;max-width:min(46vw,300px);min-height:36px;padding:0 12px;border:1px solid var(--outline-variant,#343a46);border-radius:999px;background:var(--surface-high,#1a1d23);color:var(--on-surface,#e7e9ee);font:inherit;font-size:13px;cursor:pointer}
.mhs-pill:hover:not(:disabled){background:var(--surface-highest,#262a33)}
.mhs-pill:disabled{opacity:.6;cursor:default}
.mhs-pill-name{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.mhs-dot{width:8px;height:8px;flex:0 0 auto;border-radius:50%;background:var(--on-surface-variant,#a3aab7)}
.mhs-dot.is-online{background:var(--live,#6fd3a8)}
.mhs-menu{position:fixed;z-index:61;width:min(380px,calc(100vw - 24px));max-height:min(70vh,480px);overflow:auto;padding:8px;border:1px solid var(--outline-variant,#343a46);border-radius:16px;background:var(--surface-container,#171a20);box-shadow:0 18px 48px rgb(0 0 0 / .42)}
.mhs-menu-title{padding:8px 12px;color:var(--on-surface-variant,#a3aab7);font-size:12px;font-weight:600}
.mhs-row{display:flex;align-items:center;gap:10px;width:100%;padding:8px 12px;border:0;border-radius:12px;background:transparent;color:var(--on-surface,#e7e9ee);font:inherit;text-align:left;cursor:pointer}
.mhs-row:hover:not(:disabled){background:var(--state-hover,rgba(231,233,238,.08))}
.mhs-row:disabled{cursor:default}
.mhs-row.is-offline{opacity:.62}
.mhs-row-text{display:grid;flex:1;min-width:0;gap:2px}
.mhs-row-name{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:14px}
.mhs-row-sub{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;color:var(--on-surface-variant,#a3aab7);font-size:12px}
.mhs-tag{flex-shrink:0;color:var(--live,#6fd3a8);font-size:12px;white-space:nowrap}
.mhs-tag.is-offline{color:var(--on-surface-variant,#a3aab7)}
.mhs-row-actions{display:flex;justify-content:flex-end;gap:4px;padding:0 8px 4px 30px}
.mhs-action{padding:4px 8px;border:0;border-radius:8px;background:transparent;color:var(--primary,#9db8ff);font:inherit;font-size:12px;cursor:pointer}
.mhs-action:hover:not(:disabled){background:var(--state-hover,rgba(231,233,238,.08))}
.mhs-action:disabled{opacity:.5;cursor:default}
.mhs-status{margin:4px 12px;color:var(--on-surface-variant,#a3aab7);font-size:12px}
`;

function mhsAddress(hub) {
  const port = Number(hub?.port || 8080);
  return `${hub?.host || ""}${port !== 8080 ? `:${port}` : ""}`;
}

function mhsOnline(hub, reachability) {
  const known = hub && hub.id != null ? reachability[hub.id] : null;
  if (known && typeof known.online === "boolean") return known.online;
  return true;
}

function injectHubSwitcher() {
  if (typeof document === "undefined" || !document.body) return;
  if (document.getElementById("hubSwitcher") || isConnectPage()) return;

  const ui = { hubs: [], activeHubId: null, reachability: {}, open: false, busy: false, status: "" };
  const root = document.createElement("div");
  root.id = "hubSwitcher";
  root.setAttribute("aria-label", "Hub switcher");
  root.style.display = "none";

  const style = document.createElement("style");
  style.textContent = HUB_SWITCHER_CSS;
  root.appendChild(style);

  const pill = document.createElement("button");
  pill.type = "button";
  pill.className = "mhs-pill";
  pill.setAttribute("aria-haspopup", "menu");
  pill.setAttribute("aria-expanded", "false");
  root.appendChild(pill);

  let menu = null;
  const activeHub = () => ui.hubs.find((h) => h.id === ui.activeHubId) || null;

  function closeMenu() {
    if (menu) menu.remove();
    menu = null;
    ui.open = false;
    pill.setAttribute("aria-expanded", "false");
  }

  function renderPill() {
    const active = activeHub();
    const online = active ? mhsOnline(active, ui.reachability) : false;
    pill.disabled = ui.busy;
    pill.innerHTML =
      `<span class="mhs-dot${online ? " is-online" : ""}" aria-hidden="true"></span>` +
      `<span class="mhs-pill-name">${escapeHtml(active ? active.name : "Hub")}</span>` +
      `<svg width="16" height="16" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M7 10l5 5 5-5z"/></svg>`;
  }

  function positionMenu() {
    if (!menu) return;
    const rect = pill.getBoundingClientRect();
    menu.style.top = `${Math.min(rect.bottom + 6, window.innerHeight - menu.offsetHeight - 8)}px`;
    menu.style.right = `${Math.max(8, window.innerWidth - rect.right)}px`;
  }

  function rowHtml(hub) {
    const isActive = hub.id === ui.activeHubId;
    const online = mhsOnline(hub, ui.reachability);
    const sub = [mhsAddress(hub)];
    if (!online) sub.push("Can't reach");
    const tag = isActive
      ? '<span class="mhs-tag">Connected</span>'
      : online
        ? '<span class="mhs-tag">Online</span>'
        : "<span class=\"mhs-tag is-offline\">Can't reach</span>";
    return (
      `<button type="button" class="mhs-row${online ? "" : " is-offline"}" data-mhs-act="switch" data-mhs-id="${escapeHtml(hub.id)}" role="menuitem" ${ui.busy || isActive ? "disabled" : ""}>` +
      `<span class="mhs-dot${online ? " is-online" : ""}" aria-hidden="true"></span>` +
      `<span class="mhs-row-text"><span class="mhs-row-name">${escapeHtml(hub.name)}</span>` +
      `<span class="mhs-row-sub">${escapeHtml(sub.join(" · "))}</span></span>${tag}</button>` +
      `<div class="mhs-row-actions">` +
      `<button type="button" class="mhs-action" data-mhs-act="rename" data-mhs-id="${escapeHtml(hub.id)}" ${ui.busy ? "disabled" : ""}>Rename</button>` +
      `<button type="button" class="mhs-action" data-mhs-act="remove" data-mhs-id="${escapeHtml(hub.id)}" ${ui.busy ? "disabled" : ""}>Remove</button>` +
      `</div>`
    );
  }

  function renderMenu() {
    if (!menu) return;
    menu.innerHTML =
      `<div class="mhs-menu-title" role="presentation">Your hubs</div>` +
      ui.hubs.map(rowHtml).join("") +
      (ui.status ? `<p class="mhs-status" role="status">${escapeHtml(ui.status)}</p>` : "");
    positionMenu();
  }

  function showStatus(text) {
    ui.status = text;
    if (ui.open) renderMenu();
    if (text) {
      setTimeout(() => {
        if (ui.status === text) {
          ui.status = "";
          if (ui.open) renderMenu();
        }
      }, 5000);
    }
  }

  async function refreshHubs() {
    try {
      const res = await ipcRenderer.invoke("desktop:list-hubs");
      if (res) {
        if (Array.isArray(res.hubs)) ui.hubs = res.hubs;
        if (res.activeHubId) ui.activeHubId = res.activeHubId;
        ui.reachability = res.reachability || {};
      }
    } catch {}
    renderPill();
    if (ui.open) renderMenu();
  }

  function openMenu() {
    if (ui.open || ui.busy) return;
    menu = document.createElement("div");
    menu.className = "mhs-menu";
    menu.setAttribute("role", "menu");
    menu.setAttribute("aria-label", "Your hubs");
    document.body.appendChild(menu);
    ui.open = true;
    pill.setAttribute("aria-expanded", "true");
    renderMenu();
    menu.querySelector("[data-mhs-act]:not([disabled])")?.focus();
    (async () => {
      try {
        await ipcRenderer.invoke("desktop:discover-hubs");
      } catch {}
      refreshHubs();
    })();
  }

  async function switchToHub(hub) {
    ui.busy = true;
    renderPill();
    renderMenu();
    try {
      const confirmed = await ipcRenderer.invoke("desktop:confirm-hub-switch", { dirty: hasUnsavedHubEdits() });
      if (confirmed && confirmed.ok === false) {
        ui.busy = false;
        renderPill();
        renderMenu();
        return;
      }
      const res = await ipcRenderer.invoke("desktop:switch-hub", { id: hub.id });
      if (res && res.ok) {
        window.location.hash = "#remote";
        window.location.reload();
        return;
      }
      showStatus((res && res.error) || `Could not switch to ${hub.name}.`);
    } catch (err) {
      showStatus(err?.message || `Could not switch to ${hub.name}.`);
    }
    ui.busy = false;
    renderPill();
    renderMenu();
  }

  function openRenameSheet(hub) {
    if (document.getElementById("hubRenameSheet")) return;
    closeMenu();
    const dialog = document.createElement("dialog");
    dialog.className = "sheet";
    dialog.id = "hubRenameSheet";
    dialog.setAttribute("aria-label", "Rename hub");
    dialog.innerHTML = `
    <div class="sheet-body">
      <div class="sheet-handle" aria-hidden="true"></div>
      <div class="sheet-content">
        <form id="hubRenameForm" class="m-form" novalidate>
          <h2 class="sheet-title">Rename hub</h2>
          <p class="sheet-text">Names must be different from your other hubs.</p>
          <div class="m-field">
            <label for="hubRenameInput">Hub name</label>
            <input id="hubRenameInput" name="name" type="text" autocomplete="off" maxlength="40" value="${escapeHtml(hub.name)}">
          </div>
          <p class="form-msg" id="hubRenameError" role="alert" hidden></p>
          <div style="display:flex;justify-content:flex-end;gap:var(--space-2);margin-top:var(--space-2)">
            <button type="button" class="btn btn-text" id="hubRenameCancel">Cancel</button>
            <button type="submit" class="btn btn-filled" id="hubRenameSubmit">Save</button>
          </div>
        </form>
      </div>
    </div>`;
    const close = () => {
      if (dialog.open) dialog.close();
    };
    dialog.addEventListener("click", (event) => {
      if (event.target === dialog) close();
    });
    dialog.addEventListener("close", () => {
      dialog.remove();
    });
    dialog.querySelector("#hubRenameCancel")?.addEventListener("click", close);
    dialog.querySelector("#hubRenameForm")?.addEventListener("submit", async (event) => {
      event.preventDefault();
      const input = dialog.querySelector("#hubRenameInput");
      const errEl = dialog.querySelector("#hubRenameError");
      const submitBtn = dialog.querySelector("#hubRenameSubmit");
      const name = input?.value?.trim() || "";
      const fail = (text) => {
        if (errEl) {
          errEl.textContent = text;
          errEl.hidden = false;
        }
      };
      if (!name) {
        fail("Enter a name for this hub.");
        return;
      }
      if (ui.hubs.some((h) => h.id !== hub.id && String(h.name || "").trim().toLowerCase() === name.toLowerCase())) {
        fail("That name is already used by another hub.");
        return;
      }
      if (submitBtn) submitBtn.disabled = true;
      try {
        const res = await ipcRenderer.invoke("desktop:rename-hub", { id: hub.id, name });
        if (!res || !res.ok) {
          fail(res?.error || "Could not rename that hub.");
          if (submitBtn) submitBtn.disabled = false;
          return;
        }
        ui.hubs = ui.hubs.map((h) => (h.id === hub.id ? { ...h, name: res.hub?.name || name } : h));
        renderPill();
        close();
      } catch (err) {
        fail(err?.message || "Could not rename that hub.");
        if (submitBtn) submitBtn.disabled = false;
      }
    });
    document.body.appendChild(dialog);
    dialog.showModal();
    const input = dialog.querySelector("#hubRenameInput");
    input?.focus();
    input?.select();
  }

  function openRemoveSheet(hub) {
    if (document.getElementById("hubRemoveSheet")) return;
    closeMenu();
    const dialog = document.createElement("dialog");
    dialog.className = "sheet";
    dialog.id = "hubRemoveSheet";
    dialog.setAttribute("aria-label", "Remove hub");
    dialog.innerHTML = `
    <div class="sheet-body">
      <div class="sheet-handle" aria-hidden="true"></div>
      <div class="sheet-content">
        <h2 class="sheet-title">Remove ${escapeHtml(hub.name)}?</h2>
        <p class="sheet-text">This removes the hub from this computer. Its saved sign-in is removed too.</p>
        <div style="display:flex;justify-content:flex-end;gap:var(--space-2);margin-top:var(--space-2)">
          <button type="button" class="btn btn-text" id="hubRemoveCancel">Cancel</button>
          <button type="button" class="btn btn-danger" id="hubRemoveConfirm">Remove</button>
        </div>
      </div>
    </div>`;
    const close = () => {
      if (dialog.open) dialog.close();
    };
    dialog.addEventListener("click", (event) => {
      if (event.target === dialog) close();
    });
    dialog.addEventListener("close", () => {
      dialog.remove();
    });
    dialog.querySelector("#hubRemoveCancel")?.addEventListener("click", close);
    dialog.querySelector("#hubRemoveConfirm")?.addEventListener("click", async (event) => {
      event.target.disabled = true;
      try {
        const res = await ipcRenderer.invoke("desktop:remove-hub", { id: hub.id });
        if (!res || !res.ok) {
          close();
          showStatus(res?.error || "Could not remove that hub.");
          return;
        }
        if (hub.id === ui.activeHubId) {
          if (res.active) {
            window.location.hash = "#remote";
            window.location.reload();
          } else {
            await ipcRenderer.invoke("desktop:open-connect");
            window.location.reload();
          }
          return;
        }
        close();
        refreshHubs();
      } catch (err) {
        close();
        showStatus(err?.message || "Could not remove that hub.");
      }
    });
    document.body.appendChild(dialog);
    dialog.showModal();
  }

  pill.addEventListener("click", (event) => {
    event.stopPropagation();
    if (ui.open) closeMenu();
    else openMenu();
  });
  document.addEventListener("click", (event) => {
    if (ui.open && menu && !menu.contains(event.target) && !pill.contains(event.target)) closeMenu();
  });
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && ui.open) {
      closeMenu();
      pill.focus();
    }
  });
  document.addEventListener("click", async (event) => {
    const btn = event.target.closest("[data-mhs-act]");
    if (!btn || !ui.open || !menu || !menu.contains(btn) || ui.busy) return;
    const hub = ui.hubs.find((h) => h.id === btn.dataset.mhsId);
    if (!hub) return;
    if (btn.dataset.mhsAct === "switch" && hub.id !== ui.activeHubId) switchToHub(hub);
    else if (btn.dataset.mhsAct === "rename") openRenameSheet(hub);
    else if (btn.dataset.mhsAct === "remove") openRemoveSheet(hub);
  });

  document.body.appendChild(root);

  const appbar = document.getElementById("appbar");
  const syncAppbarOffset = () => {
    try {
      root.classList.toggle("mhs-below-appbar", Boolean(appbar && !appbar.hidden));
    } catch {}
  };
  syncAppbarOffset();
  if (appbar && typeof MutationObserver !== "undefined") {
    new MutationObserver(syncAppbarOffset).observe(appbar, { attributes: true, attributeFilter: ["hidden"] });
  }

  (async () => {
    try {
      const st = await ipcRenderer.invoke("desktop:get-state");
      if (!st || st.e2e || !Array.isArray(st.hubs) || st.hubs.length === 0) {
        root.remove();
        return;
      }
      ui.hubs = st.hubs;
      ui.activeHubId = st.activeHubId || st.hubs[0].id;
      ui.reachability = st.hubReachability || {};
      renderPill();
      root.style.display = "";
    } catch {
      root.remove();
    }
  })();
}

contextBridge.exposeInMainWorld("melodiousDesktop", {
  version: 1,
  hub: {
    getState: () => ipcRenderer.invoke("desktop:get-state"),
    listHubs: () => ipcRenderer.invoke("desktop:list-hubs"),
    suggestHubName: () => ipcRenderer.invoke("desktop:suggest-hub-name"),
    switchHub: (id) => ipcRenderer.invoke("desktop:switch-hub", { id }),
    renameHub: (args) => ipcRenderer.invoke("desktop:rename-hub", args),
    removeHub: (id) => ipcRenderer.invoke("desktop:remove-hub", { id }),
    discover: () => ipcRenderer.invoke("desktop:discover-hubs"),
    connect: (args) => ipcRenderer.invoke("desktop:connect-hub", args),
    saveHubAuth: (args) => ipcRenderer.invoke("desktop:save-hub-auth", args),
    clearHubAuth: (args) => ipcRenderer.invoke("desktop:clear-hub-auth", args),
    forgetHub: (args) => ipcRenderer.invoke("desktop:forget-hub", args),
    saveClientId: (args) => ipcRenderer.invoke("desktop:save-client-id", args),
    confirmSwitch: (name) =>
      ipcRenderer.invoke("desktop:confirm-hub-switch", {
        name,
        dirty: hasUnsavedHubEdits(),
      }),
    openShell: () => ipcRenderer.invoke("desktop:open-shell"),
    openConnect: () => ipcRenderer.invoke("desktop:open-connect"),
    openSettings: () => ipcRenderer.invoke("desktop:open-settings"),
    openWizard: () => ipcRenderer.invoke("desktop:open-wizard"),
  },
  updates: {
    get: () => ipcRenderer.invoke("desktop:updates-get"),
    setEnabled: (enabled) => ipcRenderer.invoke("desktop:updates-set-enabled", { enabled }),
    setReleaseCandidates: (enabled) => ipcRenderer.invoke("desktop:updates-set-release-candidates", { enabled }),
    check: () => ipcRenderer.invoke("desktop:updates-check"),
    install: () => ipcRenderer.invoke("desktop:updates-install"),
    updateHub: () => ipcRenderer.invoke("desktop:updates-update-hub"),
    reinstallHub: () => ipcRenderer.invoke("desktop:updates-reinstall-hub"),
    onHubStep: (callback) => {
      if (typeof callback !== "function") return;
      ipcRenderer.on("desktop:hub-update-step", (_event, info) => callback(String(info?.text ?? "")));
    },
    openRelease: (url) => ipcRenderer.invoke("desktop:updates-open-release", { url }),
  },
  catalog: {
    status: () => invokeCatalog("catalog:status"),
    signIn: () => invokeCatalog("catalog:sign-in"),
    signOut: () => invokeCatalog("catalog:sign-out"),
    checkModel: (args) => invokeCatalog("catalog:check-model", args),
    search: (args) => invokeCatalog("catalog:search", args),
    download: (args) => invokeCatalog("catalog:download", args),
    remoteImage: (args) => invokeCatalog("catalog:remote-image", args),
  },
  wizard: {
    detectAndClassify: (args) => ipcRenderer.invoke("wizard:detect-classify", args),
    usbProbe: (args) => ipcRenderer.invoke("wizard:usb-probe", args),
    runAction: (args) => {
      if (!args || typeof args !== "object" || Array.isArray(args)) {
        return ipcRenderer.invoke("wizard:run-action", {});
      }
      // Never forward renderer-supplied file paths; .hfw2 bundles are chosen via native dialog in main.
      const { firmwareFile: _ignoredFirmwareFile, ...safeArgs } = args;
      return ipcRenderer.invoke("wizard:run-action", safeArgs);
    },
    installHub: (args) => {
      if (!args || typeof args !== "object" || Array.isArray(args)) {
        return ipcRenderer.invoke("wizard:install-hub", {});
      }
      // Never forward renderer-supplied file paths; local hub zips are chosen via native dialog in main.
      const {
        hubZipPath: _ignoredHubZipPath,
        keyPath: _ignoredKeyPath,
        ...safeArgs
      } = args;
      return ipcRenderer.invoke("wizard:install-hub", safeArgs);
    },
    onEvent: (callback) => {
      if (typeof callback !== "function") return;
      ipcRenderer.on("desktop:wizard-event", (_event, info) => callback(info));
    },
  },
});

function escapeHtml(value) {
  return String(value ?? "").replace(/[&<>"']/g, (c) =>
    ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]
  );
}

function openHubSignInSheet({ host = "", port = 8080 } = {}) {
  if (!document.body) return;
  if (document.getElementById("connectRoot")) return;
  if (document.getElementById("hubSignInSheet")) return;

  const dialog = document.createElement("dialog");
  dialog.className = "sheet";
  dialog.id = "hubSignInSheet";
  dialog.setAttribute("aria-label", "Sign in to the hub");
  const targetLabel = host ? `${host}${Number(port) && Number(port) !== 8080 ? `:${port}` : ""}` : "your hub";

  dialog.innerHTML = `
    <div class="sheet-body">
      <div class="sheet-handle" aria-hidden="true"></div>
      <div class="sheet-content">
        <form id="hubSignInForm" class="m-form" novalidate>
          <h2 class="sheet-title">Sign in to the hub</h2>
          <p class="sheet-text">Enter the username and password for ${escapeHtml(targetLabel)}.</p>
          <div class="m-form-fields">
            <div class="m-field">
              <label for="hubSignInUser">Username</label>
              <input id="hubSignInUser" name="username" type="text" autocomplete="off" spellcheck="false" required>
            </div>
            <div class="m-field">
              <label for="hubSignInPass">Password</label>
              <input id="hubSignInPass" name="password" type="password" autocomplete="off" required>
            </div>
          </div>
          <p class="form-msg" id="hubSignInError" role="alert" hidden></p>
          <div style="display:flex;justify-content:flex-end;gap:var(--space-2);margin-top:var(--space-2)">
            <button type="button" class="btn btn-text" id="hubSignInCancel">Cancel</button>
            <button type="submit" class="btn btn-filled" id="hubSignInSubmit">Sign in</button>
          </div>
        </form>
      </div>
    </div>
  `;

  const close = () => {
    if (dialog.open) dialog.close();
  };

  dialog.addEventListener("click", (event) => {
    if (event.target === dialog) close();
  });
  dialog.addEventListener("close", () => {
    dialog.remove();
  });

  dialog.querySelector("#hubSignInCancel")?.addEventListener("click", close);

  dialog.querySelector("#hubSignInForm")?.addEventListener("submit", async (event) => {
    event.preventDefault();
    const username = dialog.querySelector("#hubSignInUser")?.value?.trim() || "";
    const password = dialog.querySelector("#hubSignInPass")?.value || "";
    const errEl = dialog.querySelector("#hubSignInError");
    const submitBtn = dialog.querySelector("#hubSignInSubmit");
    if (!username || !password) {
      if (errEl) {
        errEl.textContent = "Enter both a username and a password.";
        errEl.hidden = false;
      }
      return;
    }
    if (submitBtn) submitBtn.disabled = true;
    try {
      const res = await ipcRenderer.invoke("desktop:save-hub-auth", {
        username,
        password,
      });
      if (!res || !res.ok) {
        if (errEl) {
          errEl.textContent = res?.error || "Could not save hub sign-in.";
          errEl.hidden = false;
        }
        if (submitBtn) submitBtn.disabled = false;
        return;
      }
      close();
      window.location.reload();
    } catch (err) {
      if (errEl) {
        errEl.textContent = err?.message || "Could not save hub sign-in.";
        errEl.hidden = false;
      }
      if (submitBtn) submitBtn.disabled = false;
    }
  });

  document.body.appendChild(dialog);
  dialog.showModal();
  dialog.querySelector("#hubSignInUser")?.focus();
}

function offerConnectScreen({ host = "", port = 8080 } = {}) {
  if (!document.body) return;
  if (document.getElementById("connectRoot")) return;
  if (document.getElementById("openConnectScreenBtn")) return;

  const target = host ? `${host}:${port}` : "your hub";
  const bar = document.createElement("div");
  bar.className = "banner";
  bar.id = "desktopUnreachableBar";
  bar.style.cssText =
    "display:flex;align-items:center;justify-content:space-between;gap:12px;padding:8px 16px;background:var(--power-container);color:var(--on-power-container);font-size:var(--fs-label)";
  bar.innerHTML = `
    <span>Can't reach ${escapeHtml(target)}</span>
    <button type="button" class="btn btn-tonal btn-sm" id="openConnectScreenBtn">Connect screen…</button>
  `;
  bar.querySelector("#openConnectScreenBtn")?.addEventListener("click", async () => {
    await ipcRenderer.invoke("desktop:open-connect");
    window.location.reload();
  });
  const mainEl = document.getElementById("main");
  if (mainEl && mainEl.parentNode) {
    mainEl.parentNode.insertBefore(bar, mainEl);
  } else {
    document.body.prepend(bar);
  }
}

ipcRenderer.on("desktop:hub-auth-required", (_event, info) => {
  if (document.readyState === "loading") {
    window.addEventListener(
      "DOMContentLoaded",
      () => openHubSignInSheet(info),
      { once: true }
    );
  } else {
    openHubSignInSheet(info);
  }
});

// #563: the Ethernet page learned the hub's Ethernet address from the
// /api/usb-eth reply (before Wi-Fi drops). Switch the remembered hub to
// it now, by record id, so the app never loses the thread; if the hub
// does not answer there yet, Hub-ID rediscovery takes over on 502s.
globalThis.addEventListener?.("melodious:hub-ethernet-address", async (event) => {
  const host = String(event?.detail?.host || "").trim();
  const port = Number(event?.detail?.port) || 8080;
  if (!host) return;
  try {
    const state = await ipcRenderer.invoke("desktop:get-state");
    const active = state?.activeHub || null;
    const result = await ipcRenderer.invoke("desktop:connect-hub", {
      host,
      port,
      id: active?.id || "",
      hubId: active?.hubId || "",
    });
    if (result?.ok) window.location.reload();
  } catch {
    // Rediscovery by Hub ID covers a hub that is not answering yet.
  }
});

ipcRenderer.on("desktop:hub-moved", (_event, info) => {
  const show = () => {
    document.getElementById("desktopUnreachableBar")?.remove();
    if (!document.body || document.getElementById("desktopMovedBar")) return;
    const bar = document.createElement("div");
    bar.className = "banner";
    bar.id = "desktopMovedBar";
    bar.style.cssText =
      "display:flex;align-items:center;gap:12px;padding:8px 16px;background:var(--power-container);color:var(--on-power-container);font-size:var(--fs-label)";
    const host = info?.host ? `${info.host}:${info.port || 8080}` : "a new address";
    bar.innerHTML = `<span>Hub moved to ${escapeHtml(host)} — reconnected.</span>`;
    const mainEl = document.getElementById("main");
    if (mainEl && mainEl.parentNode) {
      mainEl.parentNode.insertBefore(bar, mainEl);
    } else {
      document.body.prepend(bar);
    }
    setTimeout(() => bar.remove(), 8000);
  };
  if (document.readyState === "loading") {
    window.addEventListener("DOMContentLoaded", show, { once: true });
  } else {
    show();
  }
});

ipcRenderer.on("desktop:hub-unreachable", (_event, info) => {
  if (document.readyState === "loading") {
    window.addEventListener(
      "DOMContentLoaded",
      () => offerConnectScreen(info),
      { once: true }
    );
  } else {
    offerConnectScreen(info);
  }
});

ipcRenderer.on("desktop:hub-reachable", () => {
  const clearBar = () => document.getElementById("desktopUnreachableBar")?.remove();
  if (document.readyState === "loading") {
    window.addEventListener("DOMContentLoaded", clearBar, { once: true });
  } else {
    clearBar();
  }
});

function injectUpdatesShortcut() {
  const systemView = document.getElementById("view-system");
  if (!systemView) return;
  // The shell builds System on its first visit. Wait for the Software panel.
  const observer = new MutationObserver(insertShortcut);
  observer.observe(systemView, { childList: true, subtree: true });
  insertShortcut();

  function insertShortcut() {
    const hint = systemView.querySelector("#hubSoftwareUpdateHint");
    if (!hint) return;
    observer.disconnect();
    const button = document.createElement("button");
    button.type = "button";
    button.className = "btn btn-quiet";
    button.textContent = "Open desktop Updates";
    button.addEventListener("click", async (event) => {
      if (!event.isTrusted || !(await ipcRenderer.invoke("desktop:open-settings"))?.ok) return;
      window.history.replaceState(null, "", "#updates");
      window.location.reload();
    });
    hint.after(button);
  }
}

if (typeof window !== "undefined" && typeof document !== "undefined") {
  const injectDesktopControls = () => {
    injectHubSwitcher();
    injectUpdatesShortcut();
  };
  if (document.readyState === "loading") {
    window.addEventListener("DOMContentLoaded", injectDesktopControls, { once: true });
  } else {
    injectDesktopControls();
  }
}
