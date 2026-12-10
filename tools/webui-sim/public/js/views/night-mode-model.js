/* Settings: the "Night mode for the hub light" switch (#279). The hub's front light is
   red and green, on or off. With the Linux 6.18 kernel's light driver, night mode keeps it
   dark except for red errors, the pairing blink and factory mode. The stock kernel has no
   such driver, so the switch is shown but disabled there. */

/**
 * The switch row's status line, from /api/night-mode (`undefined` while loading, `null` when it
 * couldn't be read or the hub is too old to have the route) and what the page is doing
 * ("saving" or "").
 */
export function nightModeStatus(state, busy = "") {
  if (busy === "saving") return "Saving…";
  if (state === undefined) return "Checking…";
  if (!state || state.supported !== true) return "Needs the newer hub kernel";
  return "Keeps the light dark. Errors still show red.";
}

/** Whether the switch is off limits: not loaded, not supported, or being saved. */
export function nightModeDisabled(state, busy = "") {
  return !state || state.supported !== true || Boolean(busy);
}
