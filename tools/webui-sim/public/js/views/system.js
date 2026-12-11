/* System view: GET /api/system-status provides bounded read-only firmware,
   uptime, memory, uname, logs, and sign-in status. Cloud egress, discovery
   and reboot use only endpoints the hub already serves; the software panel
   only reads the hub's version and installed binaries.

   Safety shape, per the binding review:
   - the cloud blocker is one-way: when blocked there is NO disable control,
     and the combined cloud-plus-reboot action is never offered. When
     unblocked the only affordance is re-enabling the block.
   - sign-in enable/disable is a two-step confirm; the confirm names the
     username but the password is only ever read into the request body — it is
     never rendered, logged, or left in the DOM.
   - the hub installs no software over HTTP: updates come from the installer.
     This page never fetches from GitHub/the WAN.
   - the single amber primary on the whole page is "Refresh status". */

import { postHubForm, getJson, getText, probeBasicAuth } from "../api.js";
import { parseCloudFlag } from "../setup-parsers.js";
import { viewHead, notice, el, clear, dangerGuard } from "../setup-kit.js";
import {
  cloudPanelState,
  authFormError,
  authIsEnabled,
  authEnableConsequence,
  AUTH_ENABLE_WARNING,
  basicAuthorizationHeader,
  shouldProbeAuthCredentials,
  authProbeSuccessMessage,
  authProbeFailureMessage,
  authDisabledMessage,
  formatBytes,
  hubVersionSummary,
  missingBinariesRemedy,
  browserTimeZone,
  parseTimezoneConf,
  preferredTimeZone,
  timezoneFormFields,
  timezoneSummary,
  parseNtpConf,
  ntpServersError,
  ntpFormFields,
  ntpSummary,
} from "./system-model.js";
import { TZ_POSIX } from "../tz-posix.js";

export function createSystemView(section) {
  /* ---- state ---------------------------------------------------------- */
  let probe = null; // last GET /api/system-status response
  let probeError = null;
  let probeInflight = null; // dedup so one route entry = one probe
  let cloudOn = null; // boolean | null unknown
  let cloudError = null;
  let updateStatus = null;
  let updateStatusError = null;
  let hubVersion = null; // GET /api/version
  let hubVersionError = null;
  let savedZone; // undefined = not read yet, null = unset, else { zone, posix }
  let zoneError = null;
  let savedNtp; // undefined = not read yet, else the saved servers ([] = public ones)
  let ntpError = null;
  const disarms = []; // guard teardowns run on onHide

  const els = {};

  /* ---- small builders ------------------------------------------------- */

  function kvRow(label, value, { unavailable = false } = {}) {
    const dd = el("dd", { text: value, className: unavailable ? "setup-unavailable" : "" });
    return { row: el("div", { children: [el("dt", { text: label }), dd] }), dd };
  }

  function panel(title, headExtra, children) {
    return el("section", {
      className: "panel setup-panel",
      attrs: { "aria-label": title },
      children: [
        el("div", { className: "panel-head", children: [el("h3", { text: title }), headExtra].filter(Boolean) }),
        ...children,
      ],
    });
  }

  function setResult(node, kind, text) {
    clear(node);
    if (text) node.appendChild(notice(kind, text));
  }

  /* ---- bounded status probe -------------------------------------------- */

  function loadProbe() {
    if (probeInflight) return probeInflight;
    probeInflight = (async () => {
      probeError = null;
      try {
        probe = await getJson("/api/system-status");
      } catch (error) {
        probeError = error;
      }
      renderStatus();
    })().finally(() => {
      probeInflight = null;
    });
    return probeInflight;
  }

  async function loadCloud() {
    cloudError = null;
    try {
      cloudOn = parseCloudFlag(await getText("/export/cloud"));
    } catch (error) {
      cloudOn = null;
      cloudError = error;
    }
    renderCloud();
  }

  async function loadTimezone() {
    zoneError = null;
    try {
      savedZone = parseTimezoneConf(await getText("/export/timezone"));
    } catch (error) {
      savedZone = undefined;
      zoneError = error;
    }
    renderTimezone();
  }

  async function loadNtp() {
    ntpError = null;
    try {
      savedNtp = parseNtpConf(await getText("/export/ntp"));
    } catch (error) {
      savedNtp = undefined;
      ntpError = error;
    }
    renderNtp();
  }

  async function loadUpdate() {
    const [statusRes, versionRes] = await Promise.allSettled([
      getJson("/api/update-status"),
      getJson("/api/version"),
    ]);
    updateStatusError = statusRes.status === "rejected" ? statusRes.reason : null;
    if (statusRes.status === "fulfilled") updateStatus = statusRes.value;
    hubVersionError = versionRes.status === "rejected" ? versionRes.reason : null;
    hubVersion = versionRes.status === "fulfilled" ? versionRes.value : null;
    renderUpdate();
  }

  function refreshAll() {
    loadProbe();
    loadCloud();
    loadTimezone();
    loadNtp();
    loadUpdate();
  }

  /* ---- mutations ------------------------------------------------------ */

  async function enableCloud() {
    try {
      const res = await postHubForm("/system", { action: "cloud", cloudBlocker: true });
      setResult(els.cloudResult, "ok", res.msg || "Cloud blocker enabled and LAN-only egress applied.");
      await loadCloud(); // authoritative re-read of /export/cloud
    } catch (error) {
      setResult(els.cloudResult, "error", `Could not enable the cloud blocker: ${error.message}`);
    }
  }

  async function saveTimezone() {
    const fields = timezoneFormFields(els.zoneSelect.value);
    if (!fields) {
      setResult(els.zoneResult, "error", "Pick a time zone from the list.");
      return;
    }
    try {
      const res = await postHubForm("/system", fields);
      setResult(els.zoneResult, "ok", res.msg || "Time zone saved.");
      await loadTimezone();
    } catch (error) {
      setResult(els.zoneResult, "error", `Could not save the time zone: ${error.message}`);
    }
  }

  async function saveNtp() {
    const typed = els.ntpInput.value;
    const fields = ntpFormFields(typed);
    if (!fields) {
      setResult(els.ntpResult, "error", ntpServersError(typed));
      return;
    }
    try {
      const res = await postHubForm("/system", fields);
      setResult(els.ntpResult, "ok", res.msg || "Custom NTP server saved.");
      await loadNtp();
    } catch (error) {
      setResult(els.ntpResult, "error", `Could not save the custom NTP server: ${error.message}`);
    }
  }

  function clearPasswordFields() {
    if (els.passwordInput) els.passwordInput.value = "";
    if (els.confirmInput) els.confirmInput.value = "";
  }

  function showAuthProbeFailure(username, password) {
    clear(els.authResult);
    els.authResult.appendChild(notice("error", authProbeFailureMessage()));
    const recoveryActions = el("div", { className: "setup-actions" });
    const disableNow = el("button", {
      className: "btn btn-danger",
      text: "Disable sign-in now",
      attrs: { type: "button" },
    });
    disableNow.addEventListener("click", async () => {
      disableNow.disabled = true;
      try {
        const authorization = password
          ? basicAuthorizationHeader(username, password)
          : undefined;
        await postHubForm("/system", { action: "auth" }, { authorization });
        setResult(els.authResult, "ok", authDisabledMessage());
        clearPasswordFields();
        lastAuthCredentials = null;
        await loadProbe();
      } catch (error) {
        setResult(
          els.authResult,
          "error",
          `Could not disable sign-in from this page (${error.message}). ` +
            "Use SSH: delete or edit /data/codex/webui_auth.conf, then restart codex_webui.",
        );
      } finally {
        disableNow.disabled = false;
      }
    });
    recoveryActions.appendChild(disableNow);
    els.authResult.appendChild(recoveryActions);
  }

  /* Last credentials used for a successful enable (in-memory only, cleared on
     disable / hide / successful probe cleanup). Never written to storage. */
  let lastAuthCredentials = null;

  async function setAuth(enabling, username, password) {
    try {
      const fields = enabling
        ? {
            action: "auth",
            authEnabled: true,
            authUsername: username,
            ...(password ? { authPassword: password } : {}),
          }
        : { action: "auth" };
      const authorization = !enabling && lastAuthCredentials
        ? basicAuthorizationHeader(lastAuthCredentials.username, lastAuthCredentials.password)
        : undefined;
      const res = await postHubForm("/system", fields, { authorization });

      if (!enabling) {
        lastAuthCredentials = null;
        clearPasswordFields();
        setResult(els.authResult, "ok", res.msg || authDisabledMessage());
        await loadProbe();
        return;
      }

      /* Post-enable verification with an explicit Authorization header — never
         rely on the browser Basic prompt/cache (codex_webui.c webui_auth_ok). */
      if (shouldProbeAuthCredentials(password)) {
        const header = basicAuthorizationHeader(username, password);
        const probe = await probeBasicAuth("/", header);
        if (probe.ok) {
          lastAuthCredentials = { username, password };
          setResult(els.authResult, "ok", authProbeSuccessMessage(username));
          clearPasswordFields();
        } else {
          lastAuthCredentials = { username, password };
          showAuthProbeFailure(username, password);
          clearPasswordFields();
        }
      } else {
        /* Blank password keep-current: hub kept the stored secret; we cannot probe it. */
        setResult(
          els.authResult,
          "ok",
          res.msg || "Web UI sign-in setting saved (current password kept; not re-verified).",
        );
        clearPasswordFields();
      }
    } catch (error) {
      setResult(
        els.authResult,
        "error",
        error.status === 401
          ? "Sign-in required (HTTP 401) — the hub already requires credentials for this change."
          : `Sign-in change failed: ${error.message}`,
      );
    }
  }

  async function rediscover() {
    try {
      const res = await postHubForm("/system", { action: "rediscover" });
      setResult(els.mqttResult, "ok", res.msg || "MQTT discovery reload requested.");
    } catch (error) {
      setResult(els.mqttResult, "error", `Discovery reload failed: ${error.message}`);
    }
  }

  async function reboot() {
    try {
      const res = await postHubForm("/system", { action: "reboot" });
      setResult(els.rebootResult, "warn", `${res.msg || "Rebooting now."} The hub will not answer until it finishes booting.`);
    } catch (error) {
      setResult(els.rebootResult, "error", `Reboot request failed: ${error.message}`);
    }
  }

  /* ---- renders -------------------------------------------------------- */

  function renderStatus() {
    clear(els.statusNotice);
    if (probeError) {
      const msg =
        probeError.status === 401
          ? "Sign-in required (HTTP 401). The hub now asks for credentials before this page can read status."
          : `Could not read system status: ${probeError.message}`;
      els.statusNotice.appendChild(notice("error", msg));
      return;
    }
    if (!probe) return;
    els.firmwareDd.textContent = probe.firmware || "unknown";
    els.uptimeDd.textContent = probe.uptime || "—";
    els.memoryDd.textContent = probe.memTotal || "—";
    els.authModeDd.textContent = probe.authMode || "—";
    els.sysPre.textContent = [
      "--- uname ---",
      probe.uname,
      "",
      "--- memory ---",
      probe.memory,
      "",
      "--- mounts ---",
      probe.mounts,
      "",
      "--- processes ---",
      probe.processes,
    ].join("\n");
    els.logPre.textContent = probe.logs || "(no log output)";
    els.lastBootPre.textContent =
      probe.lastBoot || "(nothing recorded before this boot)";
    els.authModeLine.textContent = probe.authMode
      ? `Current mode: ${probe.authMode}.`
      : "Current mode: unknown.";
  }

  function renderCloud() {
    clear(els.cloudState);
    if (cloudError) {
      els.cloudState.appendChild(notice("error", `Could not read cloud blocker state: ${cloudError.message}`));
      return;
    }
    if (cloudOn === null) {
      els.cloudState.appendChild(el("p", { className: "mini muted", text: "Reading cloud blocker state…" }));
      return;
    }
    els.cloudState.appendChild(cloudPanelState(cloudOn).live ? els.cloudLive : els.cloudOff);
  }

  function renderTimezone() {
    if (zoneError) {
      els.zoneState.textContent = `Could not read the hub's time zone: ${zoneError.message}`;
      return;
    }
    if (savedZone === undefined) {
      els.zoneState.textContent = "Reading the hub's time zone…";
      return;
    }
    els.zoneState.textContent = timezoneSummary(savedZone);
    els.zoneSelect.value = preferredTimeZone(savedZone, browserTimeZone());
  }

  function renderNtp() {
    if (ntpError) {
      els.ntpState.textContent = `Could not read the hub's NTP server setting: ${ntpError.message}`;
      return;
    }
    if (savedNtp === undefined) {
      els.ntpState.textContent = "Reading the hub's NTP server setting…";
      return;
    }
    els.ntpState.textContent = ntpSummary(savedNtp);
    els.ntpInput.value = savedNtp.join(", ");
  }

  function renderUpdate() {
    clear(els.versionSummary);
    els.versionSummary.appendChild(el("p", { className: "mini", text: hubVersionSummary(hubVersion, hubVersionError) }));

    clear(els.binList);
    if (updateStatusError) {
      els.binList.appendChild(notice("error", `Could not read installed binaries: ${updateStatusError.message}`));
      return;
    }
    if (!updateStatus?.files?.length) return;
    const dl = el("dl", { className: "setup-kv" });
    for (const file of updateStatus.files) {
      const value = file.present ? `${formatBytes(file.size)} · md5 ${file.md5 ?? "—"}` : "not present";
      const { row } = kvRow(file.name, value);
      dl.appendChild(row);
    }
    els.binList.appendChild(dl);
    const remedy = missingBinariesRemedy(updateStatus.files);
    if (remedy) els.binList.appendChild(notice("warn", remedy));
  }

  /* ---- build the DOM once --------------------------------------------- */

  section.appendChild(
    viewHead("System", "Firmware, logs, sign-in, software version, and reboot — read from the hub, never from the internet."),
  );

  /* Status */
  els.refreshBtn = el("button", { className: "btn btn-primary", text: "Refresh status", attrs: { type: "button" } });
  els.refreshBtn.addEventListener("click", refreshAll);
  els.statusNotice = el("div", {});
  const firmware = kvRow("Firmware", "Reading…");
  const uptime = kvRow("Uptime", "Reading…");
  const memory = kvRow("Memory", "Reading…");
  const authMode = kvRow("Sign-in mode", "Reading…");
  const hubId = kvRow("Hub ID", "Not exposed by this web API", { unavailable: true });
  els.firmwareDd = firmware.dd;
  els.uptimeDd = uptime.dd;
  els.memoryDd = memory.dd;
  els.authModeDd = authMode.dd;
  els.sysPre = el("pre", { className: "mono" });
  els.logPre = el("pre", { className: "mono" });
  els.lastBootPre = el("pre", { className: "mono" });
  section.appendChild(
    panel(
      "Status",
      els.refreshBtn,
      [
        els.statusNotice,
        el("dl", { className: "setup-kv", children: [firmware.row, uptime.row, memory.row, authMode.row, hubId.row] }),
        el("p", { className: "setup-field-hint", text: "The Hub ID lives at /data/codex/hub_id on the device and is never served over HTTP." }),
        el("details", { children: [el("summary", { text: "System information" }), els.sysPre] }),
        el("details", {
          children: [
            el("summary", { text: "Logs" }),
            el("p", { className: "setup-field-hint", text: "The hub's own logs live in RAM and are capped, so they only cover this boot. Hub syslog timestamps are always in UTC." }),
            els.logPre,
          ],
        }),
        el("details", {
          children: [
            el("summary", { text: "Before the last reboot" }),
            el("p", { className: "setup-field-hint", text: "The one file Melodious keeps on the hub's flash: a line per boot and every error-level line, so a reboot does not take the evidence with it." }),
            els.lastBootPre,
          ],
        }),
      ],
    ),
  );

  /* Cloud egress (one-way) */
  els.cloudState = el("div", {});
  els.cloudResult = el("div", { className: "setup-status" });
  els.cloudEnableBtn = el("button", { className: "btn btn-secondary", text: "Enable cloud blocking", attrs: { type: "button" } });
  els.cloudEnableBtn.addEventListener("click", enableCloud);
  els.cloudLive = el("div", {
    children: [
      el("p", { children: [el("span", { className: "pill pill-live", text: "Cloud blocked · LAN-only" })] }),
      el("p", { className: "mini muted", text: "Logitech cloud services (cloudapi, PubNub, package manager) are blocked. This hub stays on the local network only." }),
      el("p", { className: "setup-field-hint", text: "Turning cloud access back on is intentionally not offered from this page." }),
    ],
  });
  els.cloudOff = el("div", {
    children: [
      notice("warn", "Cloud blocker is off — the hub may reach Logitech servers the next time it connects to a network."),
      el("div", { className: "setup-actions", children: [els.cloudEnableBtn] }),
    ],
  });
  section.appendChild(panel("Cloud egress", null, [els.cloudState, els.cloudResult]));

  /* Time zone (schedules, sunrise/sunset, the time shown on remotes) */
  const thisBrowserZone = browserTimeZone();
  els.zoneState = el("p", { className: "mini", text: "Reading the hub's time zone…" });
  els.zoneResult = el("div", { className: "setup-status" });
  els.zoneSelect = el("select", { attrs: { id: "systemTimeZone", "aria-label": "Time zone" } });
  for (const zone of Object.keys(TZ_POSIX)) {
    els.zoneSelect.appendChild(
      el("option", { text: zone === thisBrowserZone ? `${zone} (this browser)` : zone, attrs: { value: zone } }),
    );
  }
  els.zoneSelect.value = thisBrowserZone || "UTC";
  els.zoneSaveBtn = el("button", { className: "btn btn-secondary", text: "Save time zone", attrs: { type: "button" } });
  els.zoneSaveBtn.addEventListener("click", saveTimezone);
  section.appendChild(
    panel("Time zone", null, [
      els.zoneState,
      el("div", {
        children: [el("label", { text: "Time zone", attrs: { for: "systemTimeZone" } }), els.zoneSelect],
      }),
      el("p", {
        className: "setup-field-hint",
        text: "Your browser's zone is preselected. The hub clock stays in UTC; this sets the local time used by schedules, sunrise/sunset triggers, and the time shown on remotes.",
      }),
      el("div", { className: "setup-actions", children: [els.zoneSaveBtn] }),
      els.zoneResult,
    ]),
  );

  /* Custom NTP server (where the hub sets its clock from) */
  els.ntpState = el("p", { className: "mini", text: "Reading the hub's NTP server setting…" });
  els.ntpResult = el("div", { className: "setup-status" });
  els.ntpInput = el("input", {
    attrs: { id: "systemNtpServers", type: "text", autocomplete: "off", spellcheck: "false", placeholder: "ntp.example.com" },
  });
  els.ntpSaveBtn = el("button", { className: "btn btn-secondary", text: "Save NTP server", attrs: { type: "button" } });
  els.ntpSaveBtn.addEventListener("click", saveNtp);
  section.appendChild(
    panel("Custom NTP server", null, [
      els.ntpState,
      el("div", {
        children: [el("label", { text: "Custom NTP servers", attrs: { for: "systemNtpServers" } }), els.ntpInput],
      }),
      el("p", {
        className: "setup-field-hint",
        text: "Choose your own NTP servers instead of the default public ones: up to 3 host names or IPv4 addresses, separated by commas. When set, the hub asks only these. Leave empty to use the defaults.",
      }),
      el("div", { className: "setup-actions", children: [els.ntpSaveBtn] }),
      els.ntpResult,
    ]),
  );

  /* Sign-in */
  els.authModeLine = el("p", { className: "mini", text: "Current mode: reading…" });
  els.usernameInput = el("input", { attrs: { id: "sys-auth-username", type: "text", autocomplete: "username", placeholder: "admin" } });
  els.passwordInput = el("input", { attrs: { id: "sys-auth-password", type: "password", autocomplete: "new-password", placeholder: "Leave blank to keep current" } });
  els.confirmInput = el("input", { attrs: { id: "sys-auth-confirm", type: "password", autocomplete: "new-password", placeholder: "Re-enter password" } });
  els.authResult = el("div", { className: "setup-status" });
  els.enableBtn = el("button", { className: "btn btn-secondary", text: "Require sign-in", attrs: { type: "button" } });
  els.disableBtn = el("button", { className: "btn btn-danger", text: "Disable sign-in", attrs: { type: "button" } });

  /* Enable is a custom two-step so the confirm can name the live username
     (dangerGuard's consequence is fixed at setup time). The password is only
     ever read into the request body — never into this text. */
  let enableArmed = false;
  let enableConsequence = null;
  function disarmEnable() {
    if (!enableArmed) return;
    enableArmed = false;
    els.enableBtn.textContent = "Require sign-in";
    els.enableBtn.classList.remove("danger-guard-armed");
    els.enableBtn.removeAttribute("aria-describedby");
    if (enableConsequence) {
      enableConsequence.remove();
      enableConsequence = null;
    }
  }
  function readAuthForm() {
    return {
      username: els.usernameInput.value.trim(),
      password: els.passwordInput.value,
      passwordConfirm: els.confirmInput.value,
      authAlreadyEnabled: authIsEnabled(probe?.authMode),
    };
  }
  els.enableBtn.addEventListener("click", () => {
    const form = readAuthForm();
    const error = authFormError({ enabling: true, ...form });
    if (!enableArmed) {
      if (error) {
        setResult(els.authResult, "error", error);
        return;
      }
      enableArmed = true;
      els.enableBtn.textContent = "Confirm: enable sign-in";
      els.enableBtn.classList.add("danger-guard-armed");
      enableConsequence = el("p", {
        className: "danger-guard-consequence",
        text: authEnableConsequence(form.username),
      });
      enableConsequence.id = "sys-auth-enable-consequence";
      els.enableBtn.setAttribute("aria-describedby", enableConsequence.id);
      els.enableBtn.after(enableConsequence);
      return;
    }
    if (error) {
      disarmEnable();
      setResult(els.authResult, "error", error);
      return;
    }
    disarmEnable();
    setAuth(true, form.username, form.password);
  });
  els.enableBtn.addEventListener("keydown", (e) => {
    if (e.key === "Escape" && enableArmed) {
      e.preventDefault();
      disarmEnable();
    }
  });

  disarms.push(
    dangerGuard(els.disableBtn, {
      consequence: "This removes the sign-in requirement and leaves the web UI open to anyone who can reach the hub on the local network.",
      confirmLabel: "Confirm: disable sign-in",
      onConfirm: () => setAuth(false),
    }).disarm,
  );

  section.appendChild(
    panel("Sign-in", null, [
      els.authModeLine,
      el("label", { text: "Username", attrs: { for: "sys-auth-username" } }),
      els.usernameInput,
      el("label", { text: "New password", attrs: { for: "sys-auth-password" } }),
      els.passwordInput,
      el("label", { text: "Confirm password", attrs: { for: "sys-auth-confirm" } }),
      els.confirmInput,
      el("p", {
        className: "setup-field-hint",
        text: "Enter the password twice when enabling. Leave both blank only when sign-in is already on and you want to keep the current password. The password goes straight into the request body — never displayed, logged, or stored by this shell.",
      }),
      el("div", { className: "setup-actions", children: [els.enableBtn, els.disableBtn] }),
      els.authResult,
      notice("warn", AUTH_ENABLE_WARNING),
    ]),
  );

  /* Software */
  els.versionSummary = el("div", {});
  els.binList = el("div", {});
  const desktop = window.melodiousDesktop?.hub;
  const openUpdates = el("button", {
    className: "btn btn-quiet",
    text: "Open desktop Updates",
    attrs: { type: "button" },
  });
  openUpdates.addEventListener("click", async () => {
    if (!(await desktop.openSettings())?.ok) return;
    window.history.replaceState(null, "", "#updates");
    window.location.reload();
  });
  section.appendChild(
    panel("Software", null, [
      els.versionSummary,
      els.binList,
      el("p", {
        className: "setup-field-hint",
        text:
          "In the Melodious desktop app, open Settings → Updates. Use Update hub… to upgrade or Reinstall / repair hub software… to repair. " +
          "If you can't use the desktop app, run the installer from the release page.",
      }),
      ...(desktop ? [openUpdates] : []),
    ]),
  );

  /* MQTT discovery */
  els.mqttResult = el("div", { className: "setup-status" });
  els.rediscoverBtn = el("button", { className: "btn btn-quiet", text: "Reload discovery", attrs: { type: "button" } });
  els.rediscoverBtn.addEventListener("click", rediscover);
  section.appendChild(
    panel("Home Assistant discovery", null, [
      el("p", { className: "mini muted", text: "Re-publish MQTT discovery if new devices or commands do not appear after changes." }),
      el("div", { className: "setup-actions", children: [els.rediscoverBtn] }),
      els.mqttResult,
    ]),
  );

  /* Reboot */
  els.rebootResult = el("div", { className: "setup-status" });
  els.rebootBtn = el("button", { className: "btn btn-danger", text: "Reboot hub", attrs: { type: "button" } });
  disarms.push(
    dangerGuard(els.rebootBtn, {
      typedPhrase: "REBOOT",
      consequence: "All activities stop, the hub drops off the network, and it does not answer until it finishes booting.",
      confirmLabel: "Confirm reboot",
      onConfirm: reboot,
    }).disarm,
  );
  section.appendChild(
    panel("Reboot", null, [
      el("p", { className: "mini muted", text: "Restart the hub after saving settings that need a reboot to take effect." }),
      el("div", { className: "setup-actions", children: [els.rebootBtn] }),
      els.rebootResult,
    ]),
  );

  /* ---- lifecycle ------------------------------------------------------ */

  return {
    onShow() {
      refreshAll();
    },
    onHide() {
      for (const disarm of disarms) disarm();
      disarmEnable();
      lastAuthCredentials = null;
      clearPasswordFields();
    },
  };
}
