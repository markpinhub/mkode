# MKOD for Notepad++

`markk editors install --editors notepadpp` (and the installer) copies into
`%APPDATA%\Notepad++`:

| file | goes to |
| --- | --- |
| `userDefineLangs/mkod.xml` | `%APPDATA%\Notepad++\userDefineLangs\mkod.xml` |
| `mkod-lsp.xml` | `%APPDATA%\Notepad++\plugins\Config\mkod-lsp.xml` |

The user-defined language highlights `*.mkod` files; the LSP descriptor starts
`markk lsp` over stdio for the Notepad++ LSP client plugin. An existing file
with the same name is backed up as `<file>.mkod-backup` and restored on removal.
