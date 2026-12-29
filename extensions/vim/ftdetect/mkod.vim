" MKOD filetype detection for Vim (`*.mkod` -> mkod).
" Installed by `markk editors install --editors vim` (MKOD setup).
augroup mkod_filetype
  autocmd!
  autocmd BufRead,BufNewFile *.mkod setfiletype mkod
augroup END
