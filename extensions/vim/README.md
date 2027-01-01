# MKOD for Vim

Vim loads everything under `%USERPROFILE%\vimfiles` automatically. `markk
editors install --editors vim` (and the installer) copies:

| file | goes to |
| --- | --- |
| `plugin/mkod_lsp.vim` | `%USERPROFILE%\vimfiles\plugin\mkod_lsp.vim` |
| `ftdetect/mkod.vim` | `%USERPROFILE%\vimfiles\ftdetect\mkod.vim` |

`plugin/mkod_lsp.vim` registers `markk lsp` with vim-lsp
(`lsp#register_server`, stdio) when vim-lsp is installed, and
`ftdetect/mkod.vim` maps `*.mkod` to the `mkod` filetype. An existing file with
the same name is backed up as `<file>.mkod-backup` and restored on removal.
