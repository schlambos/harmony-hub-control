// The pairing result pop-up (views/remotes.js): a modal confirmDialog
// appended to <body>. It used to stay up when the user moved to another
// view and block later screens until OK was pressed, because hiding the
// Remotes section never closed it. The fix: the dialog takes an
// AbortSignal; leaving the pairing view aborts it, which closes the
// dialog and resolves it false. The outcome still shows inline on the
// Remotes page (outcomeNotice), so nothing is lost.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

class FakeDialog {
  constructor() {
    this.open = false;
    this.removed = false;
    this.listeners = {};
  }

  setAttribute() {}

  addEventListener(type, fn) {
    (this.listeners[type] ??= []).push(fn);
  }

  showModal() {
    this.open = true;
  }

  close() {
    this.open = false;
    for (const fn of this.listeners.close ?? []) fn();
  }

  remove() {
    this.removed = true;
  }

  click(event) {
    for (const fn of this.listeners.click ?? []) fn(event);
  }
}

/* Install the fake document for one test and import a fresh shell module
   against it; the caller restores the previous document afterwards. */
async function loadShell(dialogs) {
  const previous = globalThis.document;
  globalThis.document = {
    createElement: () => {
      const dialog = new FakeDialog();
      dialogs.push(dialog);
      return dialog;
    },
    body: { appendChild: () => {} },
    addEventListener: () => {},
    getElementById: () => null,
  };
  const shell = await import(`../public/js/ui/shell.js?pairing-dialog=${Date.now()}-${dialogs.length}`);
  return { shell, restore: () => { globalThis.document = previous; } };
}

/* A dialog that never answers must fail the test, not hang it. */
const settle = (promise) => Promise.race([
  promise,
  new Promise((resolve) => setTimeout(() => resolve("pending"), 2000)),
]);

describe("confirmDialog dismissed by signal", () => {
  it("closes and resolves false when the signal aborts (the user left the view)", async () => {
    const dialogs = [];
    const { shell, restore } = await loadShell(dialogs);
    try {
      const controller = new AbortController();
      const promise = shell.confirmDialog({
        title: "Remote paired",
        text: "paired in slot 3",
        confirmLabel: "OK",
        cancel: false,
        signal: controller.signal,
      });
      const dialog = dialogs.at(-1);
      assert.equal(dialog.open, true, "the dialog is showing");
      controller.abort();
      assert.equal(await settle(promise), false);
      assert.equal(dialog.open, false, "abort closed the dialog");
      assert.equal(dialog.removed, true, "the dialog element was removed");
    } finally {
      restore();
    }
  });

  it("still resolves true from its button when not aborted", async () => {
    const dialogs = [];
    const { shell, restore } = await loadShell(dialogs);
    try {
      const controller = new AbortController();
      const promise = shell.confirmDialog({
        title: "Remote paired",
        text: "paired in slot 3",
        confirmLabel: "OK",
        cancel: false,
        signal: controller.signal,
      });
      const dialog = dialogs.at(-1);
      const yes = { dataset: { answer: "yes" } };
      dialog.click({ target: { closest: () => yes } });
      assert.equal(await settle(promise), true);
      assert.equal(dialog.removed, true);
    } finally {
      restore();
    }
  });
});

describe("the pairing result dialog and leaving the view", () => {
  const view = readFileSync(new URL("../public/js/views/remotes.js", import.meta.url), "utf8");

  it("passes a signal the view aborts on hide", () => {
    assert.match(view, /new AbortController\(\)/, "pair() creates a controller for the result dialog");
    assert.match(view, /signal:\s*pairResultAbort\.signal/, "the result dialog carries that signal");
    const onHide = view.slice(view.indexOf("onHide()"), view.indexOf("confirmLeave,"));
    assert.match(onHide, /pairResultAbort\?\.abort\(\)/, "onHide aborts the result dialog");
  });
});
