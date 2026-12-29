" MKOD language server for Vim.
" Registers `markk lsp` with vim-lsp (prabirshrestha/vim-lsp) when that
" plugin is installed; without vim-lsp the autocmd simply never fires.
" Installed by `markk editors install --editors vim` (MKOD setup).
if exists('g:loaded_mkod_lsp')
  finish
endif
let g:loaded_mkod_lsp = 1

augroup mkod_lsp
  autocmd!
  autocmd User lsp_setup call lsp#register_server({
        \ 'name': 'mkod',
        \ 'cmd': {server_info -> ['markk', 'lsp']},
        \ 'allowlist': ['mkod'],
        \ })
augroup END
