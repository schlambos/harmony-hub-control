"use strict";

/** Pure Electron application menu template builder so desktop tests can check
 * menu labels without spawning Chromium. */
function buildAppMenuTemplate({
  appName = "Melodious",
  platform = process.platform,
  wizardAvailable = false,
  onCheckUpdates = () => {},
  onReinstallHub = () => {},
  onOpenSettings = () => {},
  onOpenWizard = () => {},
  onToggleDevTools = () => {},
} = {}) {
  const isMac = platform === "darwin";
  return [
    ...(isMac
      ? [
          {
            label: appName,
            submenu: [
              { role: "about" },
              {
                label: "Check for Updates…",
                click: () => onCheckUpdates(),
              },
              {
                label: "Reinstall / Repair Hub Software…",
                click: () => onReinstallHub(),
              },
              { type: "separator" },
              {
                label: "App Settings…",
                accelerator: "CmdOrCtrl+,",
                click: () => onOpenSettings(),
              },
              ...(wizardAvailable
                ? [
                    {
                      label: "Set Up a New Harmony Hub…",
                      click: () => onOpenWizard(),
                    },
                  ]
                : []),
              { type: "separator" },
              { role: "services" },
              { type: "separator" },
              { role: "hide" },
              { role: "hideOthers" },
              { role: "unhide" },
              { type: "separator" },
              { role: "quit" },
            ],
          },
        ]
      : [
          // Windows/Linux have no app menu: App Settings and setup live here.
          {
            label: "File",
            submenu: [
              {
                label: "App Settings…",
                accelerator: "CmdOrCtrl+,",
                click: () => onOpenSettings(),
              },
              ...(wizardAvailable
                ? [{ label: "Set Up a New Harmony Hub…", click: () => onOpenWizard() }]
                : []),
              {
                label: "Check for Updates…",
                click: () => onCheckUpdates(),
              },
              {
                label: "Reinstall / Repair Hub Software…",
                click: () => onReinstallHub(),
              },
              { type: "separator" },
              { role: "quit" },
            ],
          },
        ]),
    {
      label: "Edit",
      submenu: [
        { role: "undo" },
        { role: "redo" },
        { type: "separator" },
        { role: "cut" },
        { role: "copy" },
        { role: "paste" },
        { role: "selectAll" },
      ],
    },
    {
      label: "View",
      submenu: [
        { role: "reload" },
        { type: "separator" },
        { role: "resetZoom" },
        { role: "zoomIn" },
        { role: "zoomOut" },
        { type: "separator" },
        { role: "togglefullscreen" },
        { type: "separator" },
        {
          label: "Developer Tools",
          accelerator: isMac ? "Alt+Command+I" : "Ctrl+Shift+I",
          click: () => onToggleDevTools(),
        },
      ],
    },
    {
      label: "Window",
      submenu: [
        { role: "minimize" },
        ...(isMac ? [{ role: "zoom" }, { type: "separator" }, { role: "front" }] : [{ role: "close" }]),
      ],
    },
  ];
}

module.exports = { buildAppMenuTemplate };
