# Harmony Elite on-screen button icons, by @HGBaum

The icon picker for on-screen buttons shows one picture for each of the 98
icons a Harmony Elite draws from `ButtonAction.FunctionId-`. The pictures,
and the list of ids that have an icon at all, are the work of
[@HGBaum](https://github.com/HGBaum), who tested every id on his own Elite
and redrew each icon by meaning (issue #310).

- Source: https://gist.github.com/HGBaum/aa5bec369ac82e885da8bdf912e7bd5e,
  revision `50cbe47` (2026-12-06): the 98 `<FunctionId>.svg` files and
  `icons.json`, unchanged apart from `icons.json`'s line endings (LF here).
- Licence: CC0 1.0 Universal, a public-domain dedication
  (https://creativecommons.org/publicdomain/zero/1.0/). The gist's README
  says: "Free to use, including in Melodious: CC0 1.0."
- In this repository:
  - `tools/webui-sim/public/icons/screen/`: the files as published;
  - `tools/webui-sim/public/js/views/screen-icon-art.js`: generated from
    them by `tools/screen_icons.mjs` and bundled into `codex_webui`;
  - `Android/app/src/main/assets/screen-icons/`: the same pictures rendered
    to 96 by 96 PNGs for the Android app.
- Brand logos are not reproduced. Ids 89 (Windows Media Center), 161
  (TiVo), 203 (Xbox) and 204 (PlayStation) are neutral text placeholders,
  as the author made them.

The remote always draws its own built-in icon. These pictures are only a
preview of which one it will be.
