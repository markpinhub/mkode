-- MKOD filetype and language server registration (Neovim 0.11+).
-- Installed by `markk editors install --editors neovim` (MKOD setup).
vim.filetype.add({ extension = { mkod = 'mkod' } })
if vim.lsp and vim.lsp.enable then
  vim.lsp.enable('mkod')
end
