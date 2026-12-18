import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import * as api from "../public/js/api.js";
import * as model from "../public/js/views/remotes-model.js";
import * as view from "../public/js/views/remotes.js";
import { createDiagnosticsController } from "../public/js/views/remote-diagnostics.js";

const snapshot = (paired = [
  { slot: 1, equadId: "16414", skinId: "0" },
  { slot: 2, equadId: "16417", skinId: "100" },
  { slot: 4, equadId: "16417", skinId: "112" },
], captureState = "idle") => ({
  ok: true,
  checks: { remotes: { read: true, pairingOpen: false, paired, screenRemotes: paired.filter((r) => r.equadId === "16417").length } },
  capture: { state: captureState },
  verdict: { code: "ready", title: "Ready", detail: "" },
});

function rig({ reply = { ok: true, sent: true, message: "Account sent. Restart if the conflict remains." }, error = null, confirm = true, captureState = "idle" } = {}) {
  const log = [];
  const controller = createDiagnosticsController({
    api: {
      async getRemoteDiagnostics() { return snapshot(undefined, captureState); },
      async sendHubAccount(body) {
        log.push({ kind: "send", body });
        if (error) throw error;
        return reply;
      },
    },
    pausePolling() {},
    resumePolling() {},
    confirmSendHubAccount: async (slot) => {
      log.push({ kind: "confirm", slot });
      return confirm;
    },
    setTimer: () => 1,
    clearTimer() {},
  });
  return { controller, log };
}

describe("Send hub account to remote", () => {
  it("lists only paired screen slots and warns about local setup data", () => {
    assert.equal(typeof model.diagnosticsScreenRemotes, "function");
    const remotes = model.diagnosticsScreenRemotes(snapshot());
    assert.deepEqual(remotes.map((r) => r.slot), [2, 4]);
    assert.ok(remotes.every((r) => r.equadId === "16417"));
    const invalid = snapshot([
      { slot: 2.5, equadId: "16417", skinId: "100" },
      { slot: 7, equadId: "16417", skinId: "100" },
    ]);
    assert.deepEqual(model.diagnosticsScreenRemotes(invalid), []);
    assert.equal(typeof view.sendHubAccountConfirmation, "function");
    const text = view.sendHubAccountConfirmation(remotes[1]);
    assert.match(text, /slot 4/);
    assert.match(text, /hub sends its account to the chosen remote/);
    assert.match(text, /remote may clear its local setup data and sync again/);
    assert.match(text, /Wake the remote and keep it near the hub/);
    assert.match(text, /No cradle is needed/);
    assert.doesNotMatch(text, /reboot|restart the hub/i);
  });

  it("offers the explicit send before cradle or factory-reset guidance", () => {
    const text = model.ACCOUNT_CONFLICT_STEP;
    const send = text.indexOf("Send hub account to remote");
    assert.notEqual(send, -1);
    assert.match(text, /no cradle is needed/);
    assert.ok(send < text.indexOf("lift it off"));
    assert.ok(send < text.indexOf("factory-reset"));
  });

  it("renders the button, a slot chooser for multiple screens, and the inline result", () => {
    assert.equal(typeof view.diagnosticsAccountCard, "function");
    const html = view.diagnosticsAccountCard(snapshot(), {
      busy: "",
      accountResult: { ok: true, message: "Sent to slot 4. Restart if the conflict remains." },
    }, 4);
    assert.match(html, /Send hub account to remote/);
    assert.match(html, /data-diag-account-slot/);
    assert.match(html, /value="2"/);
    assert.match(html, /value="4"/);
    assert.match(html, /data-diag="send-account"/);
    assert.match(html, /data-diag-account-result/);
    assert.match(html, /Sent to slot 4\. Restart if the conflict remains\./);
    assert.equal(view.diagnosticsAccountCard(snapshot([{ slot: 1, equadId: "16414", skinId: "0" }]), {
      busy: "", accountResult: null,
    }, 0), "");
    const single = view.diagnosticsAccountCard(snapshot([{ slot: 2, equadId: "16417", skinId: "100" }]), {
      busy: "", accountResult: null,
    }, 2);
    assert.match(single, /Send hub account to remote/);
    assert.doesNotMatch(single, /data-diag-account-slot/);
  });

  it("keeps the button usable while the 5-minute check runs", () => {
    const html = view.diagnosticsAccountCard(snapshot(undefined, "running"), { busy: "", accountResult: null }, 4);
    assert.match(html, /data-diag="send-account"/);
    assert.doesNotMatch(html, /disabled/);
    assert.doesNotMatch(html, /Stop the check before sending/);
    /* The confirmation is the view's own gate: it must not turn the press away
       either (views/remotes.js has no DOM harness in these tests). */
    const source = readFileSync(new URL("../public/js/views/remotes.js", import.meta.url), "utf8");
    const confirm = source.slice(source.indexOf("async function confirmHubAccount"), source.indexOf("diagHost.addEventListener(\"change\""));
    assert.notEqual(confirm.length, 0);
    assert.doesNotMatch(confirm, /diag\.running\(\)/);
  });

  it("asks once, sends the chosen slot with confirmation, and shows the result", async () => {
    const r = rig();
    await r.controller.load();
    r.log.length = 0;
    assert.equal(typeof r.controller.sendHubAccount, "function");
    await r.controller.sendHubAccount(4);
    assert.deepEqual(r.log, [
      { kind: "confirm", slot: 4 },
      { kind: "send", body: { slot: 4, confirm: true } },
    ]);
    assert.equal(r.controller.state.accountResult.ok, true);
    assert.match(r.controller.state.accountResult.message, /Account sent/);
    assert.equal(r.controller.state.busy, "");
  });

  it("sends nothing when confirmation is declined", async () => {
    const r = rig({ confirm: false });
    await r.controller.load();
    r.log.length = 0;
    await r.controller.sendHubAccount(2);
    assert.deepEqual(r.log, [{ kind: "confirm", slot: 2 }]);
    assert.equal(r.controller.state.busy, "");
  });

  it("shows a refusal beside the button, and sends while a capture runs", async () => {
    const refused = rig({ error: new Error("The hub refused the send.") });
    await refused.controller.load();
    await refused.controller.sendHubAccount(2);
    assert.equal(refused.controller.state.accountResult.ok, false);
    assert.equal(refused.controller.state.accountResult.message, "The hub refused the send.");

    /* The check flow leaves the person in a capture: the send must still go. */
    const running = rig({ captureState: "running" });
    await running.controller.load();
    running.log.length = 0;
    await running.controller.sendHubAccount(2);
    assert.deepEqual(running.log, [
      { kind: "confirm", slot: 2 },
      { kind: "send", body: { slot: 2, confirm: true } },
    ]);
    assert.equal(running.controller.state.accountResult.ok, true);
    assert.equal(running.controller.state.busy, "");
  });

  it("posts the action, numeric slot and explicit confirmation", async () => {
    const original = globalThis.fetch;
    const calls = [];
    globalThis.fetch = async (path, options) => {
      calls.push({ path, options });
      return {
        ok: true,
        status: 200,
        text: async () => JSON.stringify({ ok: true, sent: true, message: "Sent." }),
      };
    };
    try {
      assert.equal(typeof api.sendHubAccount, "function");
      await api.sendHubAccount({ slot: 4, confirm: true });
      assert.equal(calls.length, 1);
      assert.equal(calls[0].path, "/api/remotes/diagnostics");
      assert.equal(calls[0].options.method, "POST");
      assert.deepEqual(JSON.parse(calls[0].options.body), {
        action: "send_hub_account", slot: 4, confirm: true,
      });
    } finally {
      globalThis.fetch = original;
    }
  });
});
