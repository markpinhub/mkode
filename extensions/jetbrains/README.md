# MKOD for JetBrains IDEs

`markk editors install --editors jetbrains` (and the installer) writes one
descriptor per JetBrains product found under `%APPDATA%\JetBrains`:

| file | goes to |
| --- | --- |
| `mkod-lsp.json` | `%APPDATA%\JetBrains\<Product>\lsp4ij\mkod.json` |

`<Product>` is every product folder such as `IntelliJIdea2025.1`, `PyCharm2025.1`,
`WebStorm2025.1`, `CLion2025.1`, `GoLand2025.1`, `PhpStorm2025.1`,
`Rider2025.1`, `RubyMine2025.1`, `DataGrip2025.1`, `RustRover2025.1`,
`AndroidStudio2025.1`, ... (the folder names start with the product name).
The descriptor is the MKOD user-defined language server for the LSP4IJ plugin:
it starts `markk lsp` over stdio for `*.mkod` files with the `mkod` language id.
An existing file with the same name is backed up as `<file>.mkod-backup` and
restored on removal.
