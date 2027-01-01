# MKOD for Helix

`markk editors install --editors helix` (and the installer) appends a marked
block to `%APPDATA%\helix\languages.toml`:

```toml
# >>> MKOD language server (managed by MKOD setup; do not edit this block)
[language-server.mkod]
command = "markk"
args = ["lsp"]

[[language]]
name = "mkod"
scope = "source.mkod"
file-types = ["mkod"]
comment-token = "//"
language-servers = ["mkod"]
# <<< MKOD language server
```

The rest of `languages.toml` is untouched; the original file is saved as
`languages.toml.mkod-backup` before the first merge. `markk editors remove
--editors helix` removes only the marked block (and the backup).
