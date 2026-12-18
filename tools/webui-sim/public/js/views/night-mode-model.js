/* Settings: the "Night mode for the hub light" switch (#279). The hub's front light is
   red and green, on or off. Night mode keeps it dark except for red errors, the pairing
   blink and factory mode. 3.0 runs only on the Linux 6.18 kernel, whose light driver
   provides this, so there is no stock-kernel state to show. */

/**
 * The switch row's status line, from /api/night-mode (`undefined` while loading, `null`
 * when it couldn't be read) and what the page is doing ("saving" or "").
 */
export function nightModeStatus(state, busy = "") {
  if (busy === "saving") return "Saving…";
  if (state === undefined) return "Checking…";
  if (!state) return "Couldn't check this setting";
  return "Keeps the light dark. Errors still show red.";
}

/** Whether the switch is off limits: not loaded or readable, or being saved. */
export function nightModeDisabled(state, busy = "") {
  return !state || Boolean(busy);
}
