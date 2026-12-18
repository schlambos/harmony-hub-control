import * as api from "../api.js";
import { confirmDialog, escapeHtml, listRow, screenTitle, sectionLabel, snackbar } from "../ui/shell.js";
import { pluginForm } from "./plugin-form.js";
import { RADIO_NOTICE, usesRadio } from "./plugin-pairing-model.js";

const MAX_PACKAGE = 256 * 1024;
const HEALTH = {
  ready: "Ready",
  starting: "Starting",
  stopping: "Stopping",
  backoff: "Restarting",
  quarantined: "Stopped after repeated failures",
};
const ERRORS = {
  bad_manifest: "The package manifest is invalid or uses an unsupported plugin version.",
  bad_package: "Choose a Melodious plugin package (.mpk).",
  health_failed: "The plugin did not pass its health check. The installed version was kept.",
  insufficient_memory: "This hub does not have enough memory to run plugins.",
  low_flash: "The hub does not have enough free storage to stage this package.",
  package_busy: "Another plugin change is in progress. Try again when it finishes.",
  package_too_large: "Choose a plugin package no larger than 256 KiB.",
  plugin_service_unavailable: "Plugin management is unavailable on this hub.",
  wrong_architecture: "This package isn't built for the Harmony Hub.",
};

export function createPluginsView(section) {
  section.innerHTML = `<div class="page">
    ${screenTitle("Plugins")}
    <div class="m-card">
      <div class="m-card-head"><label for="plugin-package">Choose a plugin package</label></div>
      <input id="plugin-package" type="file" accept=".mpk,application/octet-stream">
      <p class="list-note">Review the publisher, version and device types before installing.</p>
    </div>
    <p class="list-note" data-plugin-status role="status"></p>
    ${sectionLabel("Installed")}
    <div data-plugin-list></div>
    <button type="button" class="btn btn-outlined" data-plugin-refresh>Refresh health</button>
    <section class="m-card" data-plugin-devices hidden aria-label="Plugin device setup"></section>
  </div>`;

  const input = section.querySelector("#plugin-package");
  const list = section.querySelector("[data-plugin-list]");
  const status = section.querySelector("[data-plugin-status]");
  const refresh = section.querySelector("[data-plugin-refresh]");
  const devices = section.querySelector("[data-plugin-devices]");
  let plugins = [];
  let busy = false;

  function report(error) {
    status.textContent = ERRORS[error.message] ??
      (error.status === 404 ? "This hub software does not support device plugins." :
        `Plugin request failed: ${error.message}`);
  }

  async function load() {
    const [installed, health] = await Promise.all([
      api.getPlugins(),
      api.getPluginHealth().catch(() => null),
    ]);
    plugins = installed.plugins;
    const states = new Map((health?.workers ?? []).map((worker) => [worker.id, worker.health]));
    list.innerHTML = plugins.length ? `<div class="m-list">${plugins.map(({ manifest, rollback }, idx) =>
      listRow({
        title: manifest.name,
        subtitle: `${manifest.publisher} · ${manifest.version} · ${HEALTH[states.get(manifest.id)] ?? "Health unavailable"}`,
        trailing: `<button class="btn btn-text" data-devices="${idx}" type="button">Devices</button>
          ${rollback ? `<button class="btn btn-text" data-rollback="${idx}" type="button">Roll back</button>` : ""}
          <button class="btn btn-text" data-remove="${idx}" type="button">Remove</button>`,
      })).join("")}</div>` : `<p class="list-note">No plugins installed.</p>`;
  }

  async function run(work) {
    if (busy) return false;
    busy = true;
    input.disabled = true;
    refresh.disabled = true;
    status.textContent = "Checking the hub…";
    try {
      await work();
      status.textContent = "";
      return true;
    } catch (error) {
      report(error);
      return false;
    } finally {
      busy = false;
      input.disabled = false;
      refresh.disabled = false;
    }
  }

  input.addEventListener("change", () => {
    const file = input.files[0];
    input.value = "";
    if (!file) return;
    void run(async () => {
      if (file.size > MAX_PACKAGE) throw new Error("package_too_large");
      const { manifest, size } = await api.uploadPlugin(file, { inspect: true });
      const action = plugins.some(({ manifest: item }) => item.id === manifest.id) ? "Update" : "Install";
      const details = [manifest.publisher, `Version ${manifest.version}`,
        manifest.types.map((type) => type.label).join(", "), `${size.toLocaleString()} bytes`,
        ...(usesRadio(manifest) ? [RADIO_NOTICE] : [])].join(" · ");
      if (!await confirmDialog({
        title: `${action} ${manifest.name}?`,
        text: `${details}. This package runs native code on your hub.`,
        confirmLabel: action,
      })) return;
      status.textContent = "Checking and activating package…";
      await api.uploadPlugin(file);
      await load();
      snackbar(`${manifest.name} installed.`);
    });
  });

  list.addEventListener("click", (event) => {
    const selected = event.target.closest("[data-devices]");
    if (selected) {
      const item = plugins[Number(selected.dataset.devices)];
      if (item) void run(() => showDevices(item.manifest));
      return;
    }
    const button = event.target.closest("[data-rollback], [data-remove]");
    if (!button) return;
    const rollback = button.hasAttribute("data-rollback");
    const item = plugins[Number(button.dataset.rollback ?? button.dataset.remove)];
    if (!item) return;
    void run(async () => {
      const name = item.manifest.name;
      if (!await confirmDialog({
        title: rollback ? `Roll back ${name}?` : `Remove ${name}?`,
        text: rollback ? "Activate the previous version." : `Removing ${name} forgets its paired devices: they stop working and their sign-ins are deleted. Your device records and remote maps are kept; reinstalling needs pairing again.`,
        confirmLabel: rollback ? "Roll back" : "Remove",
        destructive: !rollback,
      })) return;
      await api.changePlugin(item.manifest.id, { rollback });
      devices.hidden = true;
      await load();
    });
  });

  async function showDevices(manifest) {
    const result = await api.getPluginDevices(manifest.id);
    devices.hidden = false;
    devices.innerHTML = `<div class="m-card-head">${escapeHtml(manifest.name)} devices</div>
      <div class="m-list">${manifest.types.map((type, i) => listRow({
        title: type.label,
        trailing: `<button type="button" class="btn btn-text" data-add="${i}">Add device</button>`,
      })).join("")}${result.devices.map((device, i) => listRow({
        title: device.name,
        trailing: `<button type="button" class="btn btn-text" data-edit="${i}">Settings</button>`,
      })).join("")}</div><div data-plugin-form></div>`;
    const slot = devices.querySelector("[data-plugin-form]");
    function edit(type, device) {
      if (!type) {
        status.textContent = "This plugin version does not provide the device's settings.";
        return;
      }
      slot.replaceChildren(pluginForm(type, device, async (values) => {
        await run(async () => {
          await api.savePluginDevice({ pluginId: manifest.id, ...values });
          await showDevices(manifest);
          snackbar(device ? "Plugin device settings saved." : "Plugin device added.");
        });
      }, () => slot.replaceChildren(), manifest));
      slot.querySelector("input")?.focus();
    }
    for (const button of devices.querySelectorAll("[data-add]")) {
      button.onclick = () => edit(manifest.types[Number(button.dataset.add)]);
    }
    for (const button of devices.querySelectorAll("[data-edit]")) {
      button.onclick = () => {
        const device = result.devices[Number(button.dataset.edit)];
        edit(manifest.types.find((type) => type.id === device.typeId), device);
      };
    }
  }

  refresh.addEventListener("click", () => void run(load));
  return { onShow: () => void run(load) };
}
