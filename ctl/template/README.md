# {{title}}

A Kintsugi project.

```sh
kintsugictl main.pz               # run the program
kintsugictl main.pz -- 2          # with arguments: args() in the script
kintsugictl -d main.pz            # also show where each name comes from
kintsugictl tools/list_data.pz    # a terminal tool
```

| Path | What goes there |
|---|---|
| `main.pz` | Entry point: a terminal program |
| `project.pz` | Name and icon of the app in the menu (`!# name`, `!# icon`) and the files it needs installed (`!# files`); `!# connect` and `!# permission` shared by every `.pz` |
| `lib/` | Helper functions: `!# import "./lib/format.pz" in fmt` |
{{module}}| `modules/` | Daemon modules (data shared between programs): `!# connect "./modules/notes.pz" in notes` |
| `data/` | JSON and text: `!# charget` (when compiling) or `fs.json` (when running) |
| `tools/` | Terminal scripts |

Paths written in a `.pz` are relative to that file.
