;; Both basename-only and full filenames are valid Guile backtrace settings.
(define (configure style)
  (catch #t
    (lambda ()
      (debug-options (list 'show-file-name style 'backtrace))
      (and (memq 'backtrace (debug-options)) #t))
    (lambda (key . args) key)))
(write (map configure '(base #t)))
(newline)
