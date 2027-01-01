# MKOD for Zed

`markk editors install --editors zed` (and the installer) merges the `lsp.mkod`
entry of `settings.json` into `%APPDATA%\Zed\settings.json`:

```json
"lsp": {
  "mkod": {
    "binary": { "path": "markk", "arguments": ["lsp"] },
    "file_types": ["mkod"]
  }
}
```

Every other key of `settings.json` is kept. The original file is saved as
`settings.json.mkod-backup` before the first merge; `markk editors remove
--editors zed` deletes only `lsp.mkod` (and the backup).
