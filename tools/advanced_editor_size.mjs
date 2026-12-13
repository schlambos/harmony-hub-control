#!/usr/bin/env bun
/* The advanced editor's minified size (docs/ADVANCED_EDITOR_REBUILD.md §8.7):
   its own modules and stylesheet, minified by bun as the shell bundle is,
   with every module it shares with the rest of the shell left out (those are
   in the bundle anyway). Fails over the budget: the old editor's 95,424 B.

   bun tools/advanced_editor_size.mjs */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const BUDGET = 95_424;
const ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");
const VIEWS = join(ROOT, "tools/webui-sim/public/js/views");
const OWN = ["advanced-editor.js", "advanced-editor-model.js", "advanced-editor-rules.js", "advanced-editor-json.js"];

const js = await Bun.build({
  entrypoints: [join(VIEWS, "advanced-editor.js")],
  minify: true,
  format: "esm",
  target: "browser",
  plugins: [{
    name: "shared-modules-out",
    setup(build) {
      build.onResolve({ filter: /^\.\.?\// }, (args) => {
        const name = args.path.split("/").pop();
        return OWN.includes(name) && !args.path.startsWith("../") ? undefined : { path: args.path, external: true };
      });
    },
  }],
});
if (!js.success) throw new Error(js.logs.join("\n"));
const css = await Bun.build({ entrypoints: [join(ROOT, "tools/webui-sim/public/css/advanced-editor.css")], minify: true });
if (!css.success) throw new Error(css.logs.join("\n"));
const jsBytes = (await js.outputs[0].arrayBuffer()).byteLength;
const cssBytes = (await css.outputs[0].arrayBuffer()).byteLength;
const total = jsBytes + cssBytes;
const raw = [...OWN.map((f) => join(VIEWS, f)), join(ROOT, "tools/webui-sim/public/css/advanced-editor.css")]
  .reduce((n, f) => n + readFileSync(f).length, 0);
console.log(`advanced editor: ${jsBytes} B JS + ${cssBytes} B CSS = ${total} B minified (${raw} B source); budget ${BUDGET} B`);
if (total > BUDGET) {
  console.error(`over budget by ${total - BUDGET} B`);
  process.exit(1);
}
