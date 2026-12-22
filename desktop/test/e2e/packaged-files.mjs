/* The files the packaged app must carry in app.asar, shared by the macOS
   and Windows packaged-app tests so the two lists cannot drift apart.
   desktop/test/packaged-files.test.mjs checks this against what
   electron-builder.yml packages (src/** and build/shell/**) on every
   `npm test`, so a new source file fails there instead of failing
   test:dist against a built app. */

export const SHELL_FILES = ["index.html", "harmony-shell.js", "harmony-shell.css"];

export const SRC_FILES = [
  "src/main.js", "src/menu.js", "src/preload.js", "src/scheme.js", "src/security.js", "src/settings.js",
  "src/plain-errors.js",
  "src/discovery.js", "src/ipc.js", "src/updates.js", "src/self-update.js",
  "src/hub-update.js", "src/hub-update/hub_update.sh", "src/hub-reinstall.js", "src/hub-names.js",
  "src/layout-r-backup.js", "src/layout-r-migrate.js", "src/layout-r-journal.js",
  "src/catalog/oauth.js", "src/catalog/client.js", "src/catalog/signin-window.js", "src/catalog/images.js",
  "src/connect/index.html", "src/connect/connect.js", "src/connect/images.js",
  "src/wizard/index.js", "src/wizard/bridge.js", "src/wizard/classifier.js",
  "src/wizard/flow.js", "src/wizard/installer.js",
];
