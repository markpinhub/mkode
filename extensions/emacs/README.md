# MKOD for Emacs

`markk editors install --editors emacs` (and the installer) writes into
`%APPDATA%\.emacs.d` (or `%USERPROFILE%\.emacs.d` when that folder exists):

| file | goes to |
| --- | --- |
| `mkod-lsp.el` | `%APPDATA%\.emacs.d\mkod-lsp.el` |
| `init.el` block | `%APPDATA%\.emacs.d\init.el` |

`mkod-lsp.el` defines `mkod-mode`, maps `*.mkod` to it and registers
`("markk" "lsp")` with eglot. `init.el` gets a marked block:

```elisp
;; >>> MKOD language server (managed by MKOD setup; do not edit this block)
(load (expand-file-name "mkod-lsp.el" user-emacs-directory) t)
;; <<< MKOD language server
```

The rest of `init.el` is untouched; the original file is saved as
`init.el.mkod-backup` before the first merge. `markk editors remove --editors
emacs` removes the block and `mkod-lsp.el`, keeping the foreign settings.
