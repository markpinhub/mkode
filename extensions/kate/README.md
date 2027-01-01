# MKOD for Kate

`markk editors install --editors kate` (and the installer) copies into
`%LOCALAPPDATA%\kate`:

| file | goes to |
| --- | --- |
| `lspclient/mkod.json` | `%LOCALAPPDATA%\kate\lspclient\mkod.json` |
| `syntax/mkod.xml` | `%LOCALAPPDATA%\kate\syntax\mkod.xml` |

Kate's LSP client reads every `lspclient/*.json`; the descriptor starts
`markk lsp` over stdio for the `MKOD` highlighting mode that `syntax/mkod.xml`
defines. An existing file with the same name is backed up as
`<file>.mkod-backup` and restored on removal.
