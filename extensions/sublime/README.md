# MKOD for Sublime Text

`markk editors install --editors sublime` (and the installer) copies two files
into `%APPDATA%\Sublime Text\Packages\User`:

| file | purpose |
| --- | --- |
| `mkod.sublime-syntax` | syntax definition with the `source.mkod` scope |
| `LSP-mkod.sublime-settings` | LSP client: `["markk", "lsp"]`, selector `source.mkod` |

The LSP package (sublimelsp/LSP) picks up `LSP-mkod.sublime-settings` from
`Packages/User`; the server speaks LSP over stdio. An existing file with the
same name is backed up as `<file>.mkod-backup` and restored on removal.
