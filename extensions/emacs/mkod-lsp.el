;;; mkod-lsp.el --- MKOD major mode and language server (eglot) -*- lexical-binding: t; -*-
;; Installed by `markk editors install --editors emacs` (MKOD setup).
;; `init.el` loads this file; eglot starts `markk lsp` for *.mkod buffers.

(define-derived-mode mkod-mode prog-mode "MKOD"
  "Major mode for MKOD source files."
  (setq-local comment-start "// ")
  (setq-local comment-end "")
  (setq-local indent-tabs-mode nil))

(add-to-list 'auto-mode-alist '("\\.mkod\\'" . mkod-mode))

(with-eval-after-load 'eglot
  (add-to-list 'eglot-server-programs '(mkod-mode . ("markk" "lsp"))))

(provide 'mkod-lsp)
;;; mkod-lsp.el ends here
