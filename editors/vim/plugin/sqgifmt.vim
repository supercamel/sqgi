" A :%! filter replaces the buffer even when the formatter exits with an error.
if exists('g:loaded_sqgifmt')
  finish
endif
let g:loaded_sqgifmt = 1

function! s:Format() abort
  let original = getline(1, '$')
  let formatted = systemlist('sqgifmt', join(original, "\n") . "\n")
  if v:shell_error || len(formatted) != len(original)
    echohl WarningMsg
    echomsg 'SQGI formatting failed: ' . get(formatted, 0, 'unexpected output')
    echohl None
    return
  endif
  if formatted !=# original
    let view = winsaveview()
    call setline(1, formatted)
    call winrestview(view)
  endif
endfunction

command! SqgiFormat call <SID>Format()
