-- MKOD language server for Neovim 0.11+ (vim.lsp.config / vim.lsp.enable).
-- Installed by `markk editors install --editors neovim` (MKOD setup).
return {
  cmd = { 'markk', 'lsp' },
  filetypes = { 'mkod' },
  root_markers = { 'mkod.toml', '.git' },
}
