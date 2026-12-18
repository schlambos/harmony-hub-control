/* Generic plugin device identity and last-outcome formatting. No DOM or network. */

const PLUGIN_TAG = /^melodious-plugin-([a-z0-9][a-z0-9_.-]*):/;

export function pluginIdentity(value) {
  const device = value?.Device ?? value?.entry?.Device ?? value ?? {};
  const autoId = String(device.AutoDetectedDevice?.Id ?? "");
  const match = autoId.match(PLUGIN_TAG);
  if (!match) return null;
  const tokens = Array.isArray(device.Tokens?.Parameters) ? device.Tokens.Parameters : [];
  const token = (key) => tokens.find((parameter) => parameter?.Key === key)?.Value;
  return {
    pluginId: match[1],
    deviceId: String(token("{d}") ?? ""),
    revision: String(token("{pluginRevision}") ?? ""),
  };
}

export function pluginOutcomeText(health, identity) {
  if (!identity?.pluginId || !identity.deviceId) return "identify the plugin device first";
  const worker = (health?.workers ?? []).find((item) => item.id === identity.pluginId);
  if (!worker) return "status unavailable";
  if (worker.health !== "ready") return worker.health || "status unavailable";
  const record = (worker.devices ?? []).find((item) => item.id === identity.deviceId &&
    (!identity.revision || !item.settingsRevision || item.settingsRevision === identity.revision));
  if (!record?.state) return "no command result yet";
  if (record.stale) return "last result is stale";
  const outcome = record.state.error || record.outcome || "no command result yet";
  return `${outcome}${record.state.reachable === false ? " · not reachable" : ""}`;
}
