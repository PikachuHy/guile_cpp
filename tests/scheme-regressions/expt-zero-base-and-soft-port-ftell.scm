;; Regression: GNU Guile 1.8.8 returns exact 0 for `(expt 0 -k)` and
;; `(integer-expt 0 -k)` when `k` is a positive exact integer, returns
;; `+nan.0+nan.0i` for `0^z` with non-real complex `z`, and throws `misc-error`
;; (rather than `system-error` EBADF) when calling `ftell` on a soft port.

(define (err-or-val thunk)
  (catch #t
    (lambda () (list 'val (thunk)))
    (lambda (key . args) (list 'err key))))

(let ((z1 (expt 0 1+1i))
      (z2 (expt 0 -1+1i))
      (sp (make-soft-port (vector write-char #f #f #f #f) "w")))
  (write (list
    (err-or-val (lambda () (expt 0 -1)))
    (err-or-val (lambda () (expt 0 -5)))
    (err-or-val (lambda () (integer-expt 0 -1)))
    (list (nan? (real-part z1)) (nan? (imag-part z1))
          (nan? (real-part z2)) (nan? (imag-part z2)))
    (err-or-val (lambda () (ftell sp)))))
  (newline))
