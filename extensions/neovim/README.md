# MKOD for Neovim

Neovim 0.11+ reads language-server definitions from `lsp/<name>.lua` in its
configuration folder (`%LOCALAPPDATA%\nvim` on Windows) and loads them with
`vim.lsp.enable`.

`markk editors install --editors neovim` (and the installer) copies:

| file | goes to |
| --- | --- |
| `lsp/mkod.lua` | `%LOCALAPPDATA%\nvim\lsp\mkod.lua` |
| `ftdetect/mkod.lua` | `%LOCALAPPDATA%\nvim\ftdetect\mkod.lua` |

`lsp/mkod.lua` starts `markk lsp` over stdio for `*.mkod` files;
`ftdetect/mkod.lua` registers the `mkod` filetype and enables the server.
An existing file with the same name is saved as `<file>.mkod-backup` first and
restored by `markk editors remove --editors neovim`.
