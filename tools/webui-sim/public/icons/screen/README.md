# On-screen button icons

Picker images for the 98 icons a Harmony Elite draws on an on-screen
button, one per `FunctionId`: `<FunctionId>.svg`, with `icons.json`
describing each.

They are by @HGBaum, from
https://gist.github.com/HGBaum/aa5bec369ac82e885da8bdf912e7bd5e (revision
`50cbe47`), dedicated to the public domain under CC0 1.0. The files here are
unchanged apart from `icons.json`'s line endings, except `215.svg`: @HGBaum's
corrected drawing for rc3 (an open clapperboard behind a pair of music
notes; #310), same CC0 dedication. See [`third_party/hgbaum-screen-icons/`](../../../../../third_party/hgbaum-screen-icons/README.md).

The drawings are redrawn by meaning from photos of the remote, not copied
from Logitech's artwork, and the remote always draws its own icon for the
chosen id. Brand logos are not reproduced: 89 (Media Center), 161 (TiVo),
203 (Xbox) and 204 (PlayStation) are neutral text placeholders.

## How the apps use them

The hub's web server has no folder of loose files, so the icons are built
into the web bundle:

```sh
node tools/screen_icons.mjs          # rewrite js/views/screen-icon-art.js
node tools/screen_icons.mjs --check  # fail when it is out of date
```

To change or add an icon, put `<FunctionId>.svg` here (same `<svg>` opening
tag as the others), list it in `icons.json`, run the first command and
repin `codex_webui`. An id listed in `js/views/screen-icons.js` without a
picture here shows its text mark instead.

The Android app carries the same pictures as 96 by 96 PNGs in
`Android/app/src/main/assets/screen-icons/`.
