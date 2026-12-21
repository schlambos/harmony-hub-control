/* Browser-side reader for the Logitech global catalog packages that
   tools/catalog/harmony_catalog.py downloads (schema 0.2.0).

   The flow this enables: the owner signs in to their own Logitech account
   on their computer, the helper downloads a device's command set (and any
   matching protocol records from the account's ProtocolList), and the
   browser then imports the commands this hub can play — KeyCodes whose
   named protocol is already on the hub, built into the hub, or validly
   bundled in the package. Raw codes pass through untouched. Everything
   unimportable is reported by name, never silently dropped. */

/** True when `pkg` is a schema 0.2.0 Logitech catalog package. */
export function isCatalogPackage(pkg) {
  return Boolean(
    pkg &&
      typeof pkg === "object" &&
      !Array.isArray(pkg) &&
      pkg.schema_version === "0.2.0" &&
      Array.isArray(pkg.resources?.global_language_commands),
  );
}

/** True when `record` looks like a usable Harmony IrProtocol definition. */
export function isValidProtocolRecord(record) {
  if (!record || typeof record !== "object" || Array.isArray(record)) return false;
  if (record.__type !== "IrProtocol") return false;
  const pid = record["Id-"];
  if (!Number.isInteger(pid) || pid <= 0 || pid > 999999) return false;
  const name = record.Name;
  if (typeof name !== "string" || !name || name.length > 127) return false;
  if (/[:\\"\u0000-\u001f\u007f]/.test(name)) return false;
  const freq = record.CarrierFrequency;
  if (typeof freq !== "number" || !Number.isFinite(freq) || freq < 10000 || freq > 500000) {
    return false;
  }
  if (!record.KeyCode || typeof record.KeyCode !== "object" || Array.isArray(record.KeyCode)) {
    return false;
  }
  if (!Array.isArray(record.IRSegments)) return false;
  if (record.CodeSegments !== undefined && record.CodeSegments !== null && !Array.isArray(record.CodeSegments)) {
    return false;
  }
  const hasIr = record.IRSegments.some((s) => s && typeof s === "object" && !Array.isArray(s));
  const hasCode =
    Array.isArray(record.CodeSegments) &&
    record.CodeSegments.some((s) => s && typeof s === "object" && !Array.isArray(s));
  return hasIr || hasCode;
}

/** Valid IrProtocol records bundled inside a catalog package, deduplicated by Id- and Name. */
export function packageProtocols(packageJson) {
  const raw = packageJson?.resources?.protocols;
  if (!Array.isArray(raw)) return [];
  const valid = [];
  const seenIds = new Set();
  const seenNames = new Set();
  for (const proto of raw) {
    if (!isValidProtocolRecord(proto)) continue;
    const pid = proto["Id-"];
    const name = proto.Name;
    if (seenIds.has(pid) || seenNames.has(name)) continue;
    seenIds.add(pid);
    seenNames.add(name);
    valid.push(proto);
  }
  return valid;
}

/**
 * Convert a 0.2.0 catalog package into import rows plus a report of what
 * was left out and why. `hubProtocolNames` is the set of protocol names
 * with a ProtocolList record on this hub (or built into the hub). Valid
 * protocol records bundled in `packageJson.resources.protocols` also make
 * their KeyCodes importable and are returned in `protocolsToAdd`.
 * @returns {{ rows: Array, skipped: Array, protocolsUsed: string[], missingProtocols: string[], protocolsToAdd: Array }}
 */
export function catalogRows(packageJson, hubProtocolNames, { bundled: hubTakesBundled = true } = {}) {
  const resources = packageJson?.resources ?? {};
  const commands = Array.isArray(resources.global_language_commands)
    ? resources.global_language_commands
    : [];
  const have = new Set(hubProtocolNames ?? []);
  const bundledByName = new Map();
  for (const proto of packageProtocols(packageJson)) {
    bundledByName.set(proto.Name, proto);
  }
  const rows = [];
  const skipped = [];
  const used = new Set();
  const missing = new Set();
  const updateHub = new Set();
  const toAddByName = new Map();
  for (const command of commands) {
    const name = String(command?.Name ?? "").trim();
    if (!name) {
      skipped.push({ name: "(unnamed)", reason: "no command name" });
      continue;
    }
    const keycode = typeof command?.KeyCode === "string" ? command.KeyCode : "";
    const raw = typeof command?.Raw === "string" ? command.Raw : "";
    if (keycode.startsWith("G:")) {
      const protocol = keycode.slice(2).split(":", 1)[0];
      if (!protocol) {
        skipped.push({ name, reason: "KeyCode names no protocol" });
        continue;
      }
      if (!have.has(protocol)) {
        const bundled = bundledByName.get(protocol);
        if (!bundled || !hubTakesBundled) {
          missing.add(protocol);
          // A newer hub could add it (built in, or from the package): say so.
          if (bundled || BUILTIN_HUB_PROTOCOLS.includes(protocol)) updateHub.add(protocol);
          skipped.push({ name, reason: `protocol “${protocol}” is not on this hub` });
          continue;
        }
        toAddByName.set(protocol, bundled);
      }
      used.add(protocol);
      rows.push({ name, keycode, raw: "", protocol });
    } else if (raw) {
      rows.push({ name, keycode: "", raw, protocol: "" });
    } else if (keycode) {
      skipped.push({ name, reason: "KeyCode is not in Harmony G: form" });
    } else {
      skipped.push({ name, reason: "no KeyCode or Raw code" });
    }
  }
  return {
    rows,
    skipped,
    protocolsUsed: [...used].sort(),
    missingProtocols: [...missing].sort(),
    protocolsToAdd: [...toAddByName.values()],
    updateHubProtocols: [...updateHub].sort(),
    protocolFetch: packageProtocolFetch(packageJson),
  };
}

/** The exporter's note on fetching protocol records from Logitech, or null (older packages). */
export function packageProtocolFetch(packageJson) {
  const note = packageJson?.resources?.protocol_fetch;
  if (!note || typeof note !== "object" || Array.isArray(note) || typeof note.status !== "string") return null;
  const add = note.account_add;
  const accountAdd =
    add && typeof add === "object" && !Array.isArray(add) && typeof add.status === "string"
      ? { status: add.status, detail: typeof add.detail === "string" ? add.detail : "" }
      : null;
  return { status: note.status, detail: typeof note.detail === "string" ? note.detail : "", accountAdd };
}

/**
 * Why Logitech sent no definition, from the exporter's note: a package made
 * before Melodious fetched protocols with the device, Logitech listing
 * nothing even with the device added to the account, or a failed fetch.
 */
function missingProtocolReason(fetch, names) {
  const these = names.length > 1 ? "them" : "it";
  if (!fetch || fetch.status === "not-needed" || (fetch.status === "ok" && !fetch.accountAdd)) {
    return ` This package was downloaded before Melodious fetched IR protocols along with the device. ` +
      `Download the device from the Logitech catalog again and ${names.length > 1 ? "the protocols come" : "the protocol comes"} with it.`;
  }
  if (fetch.accountAdd?.status === "ok") {
    return ` Logitech didn't provide ${these} for this device, even with the device added to your Logitech account.`;
  }
  if (fetch.accountAdd?.status === "declined") {
    return ` ${names.length > 1 ? "They aren't" : "It isn't"} on your Logitech account. Download the device again and ` +
      `allow Melodious to briefly add it to your Logitech account; ${names.length > 1 ? "the protocols come" : "the protocol comes"} with it.`;
  }
  if (fetch.accountAdd?.status === "no-hub") {
    return ` Your Logitech account has no Harmony hub or remote registered, and Logitech only adds devices to an ` +
      `account that has one, so it can't provide ${these}. Nothing was added to your account.`;
  }
  const detail = fetch.accountAdd?.detail || fetch.detail;
  return ` Logitech didn't provide ${these}${detail ? ` (${detail})` : ""}.`;
}

/**
 * Protocols the hub knows natively (BUILTIN_PROTOCOLS /
 * ensure_builtin_protocol_for_id in payload/source/codex_webui.c) and
 * automatically writes to ProtocolList.json on import, even on a brand-new
 * blank hub whose ProtocolList starts empty.
 */
export const BUILTIN_HUB_PROTOCOLS = Object.freeze([
  "Toshiba 32 Bit",
  "Sony 15 Bit",
  "Sony 20 Bit",
  "Cambridge 32 Bit Dual",
  "Saitek 11 Bit",
  "MemorexO1 32 Bit",
  "Samsung 16 and 20 Bit",
]);

/** What a hub older than 2.5.0 adds by itself, and it takes no bundled protocols. */
export const LEGACY_BUILTIN_HUB_PROTOCOLS = Object.freeze(["Toshiba 32 Bit", "MemorexO1 32 Bit"]);

function releaseAtLeast(version, [major, minor, patch]) {
  const m = /^(\d+)\.(\d+)\.(\d+)/.exec(typeof version === "string" ? version : "");
  if (!m) return false;
  const v = [Number(m[1]), Number(m[2]), Number(m[3])];
  const want = [major, minor, patch];
  for (let i = 0; i < 3; i++) if (v[i] !== want[i]) return v[i] > want[i];
  return true;
}

/**
 * What this hub's /api/catalog-import adds by itself, from its parsed
 * GET /api/version reply (null when the hub has no such route or can't be
 * asked): `builtin` protocol names and whether it takes `bundled` protocol
 * records. The hub's own `catalogProtocols` wins; a 2.5.0 hub predates that
 * field but has the six built-ins; anything older has two and no bundling,
 * so an app newer than its hub never promises commands the hub will refuse.
 */
export function hubCatalogSupport(versionJson) {
  const declared = versionJson?.catalogProtocols;
  if (declared && typeof declared === "object" && Array.isArray(declared.builtin)) {
    return {
      builtin: declared.builtin.filter((n) => typeof n === "string" && n),
      bundled: declared.bundled === true,
    };
  }
  if (releaseAtLeast(versionJson?.version, [2, 5, 0])) {
    return { builtin: [...BUILTIN_HUB_PROTOCOLS], bundled: true };
  }
  return { builtin: [...LEGACY_BUILTIN_HUB_PROTOCOLS], bundled: false };
}

/** Protocol names the hub has, read from an exported ProtocolList. */
export function hubProtocolNames(protocolList) {
  const protocols = Array.isArray(protocolList?.Protocols) ? protocolList.Protocols : [];
  return protocols.map((p) => String(p?.Name ?? "")).filter(Boolean);
}

/**
 * Protocol names the hub can accept for catalog KeyCodes, given a parsed
 * `/export/protocols` ProtocolList export: every name already in ProtocolList
 * plus the hub's built-in protocols (`builtin`, from hubCatalogSupport).
 * Returns null if `protocolList` is not a valid ProtocolList object.
 */
export function supportedHubProtocolNames(protocolList, builtin = BUILTIN_HUB_PROTOCOLS) {
  if (!protocolList || typeof protocolList !== "object" || !Array.isArray(protocolList.Protocols)) {
    return null;
  }
  const merged = [...hubProtocolNames(protocolList)];
  const seen = new Set(merged);
  for (const name of builtin) {
    if (!seen.has(name)) {
      seen.add(name);
      merged.push(name);
    }
  }
  return merged;
}

/**
 * Human explanation when a catalog package needs missing IR protocols: which
 * ones, and why. Pass the whole catalogRows result to also say when updating
 * the hub would fix it, and why Logitech sent no definition.
 */
export function missingProtocolsHint(missingOrResult) {
  const result = Array.isArray(missingOrResult) ? { missingProtocols: missingOrResult } : (missingOrResult ?? {});
  const list = Array.isArray(result.missingProtocols) ? result.missingProtocols.filter(Boolean) : [];
  if (!list.length) return "";
  const updatable = new Set(Array.isArray(result.updateHubProtocols) ? result.updateHubProtocols : []);
  const update = list.filter((p) => updatable.has(p));
  const absent = list.filter((p) => !updatable.has(p));
  const parts = [];
  if (update.length) {
    parts.push(
      `This hub's Melodious software is too old to add ${update.join(", ")}. ` +
        "Update the hub's software, then open this package again.",
    );
  }
  if (absent.length) {
    parts.push(
      `This hub doesn't have the IR protocol ${absent.join(", ")}, so it can't send those commands.` +
        missingProtocolReason(result.protocolFetch, absent),
    );
  }
  return parts.join(" ");
}

/** Human summary of a conversion, for the sheet's status line. */
export function describeCatalogRows(result) {
  const { rows, skipped, protocolsUsed, missingProtocols, protocolsToAdd } = result;
  const bits = [`${rows.length} importable`];
  if (protocolsUsed.length) bits.push(`protocols: ${protocolsUsed.join(", ")}`);
  if (Array.isArray(protocolsToAdd) && protocolsToAdd.length) {
    bits.push(`adds protocols: ${protocolsToAdd.map((p) => p.Name).sort().join(", ")}`);
  }
  if (skipped.length) bits.push(`${skipped.length} skipped`);
  if (missingProtocols.length) bits.push(`missing on hub: ${missingProtocols.join(", ")}`);
  return bits.join(" · ");
}
