;; Regression: core `filter` / `filter!` and SRFI-13 `string-fold`,
;; `string-fold-right`, `string-unfold`, and `string-unfold-right` must validate
;; all procedure arguments upfront (even on empty inputs or immediate stop).
(use-modules (srfi srfi-13))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (key . args) key)))

(write (list
  (err-key (lambda () (filter 123 '())))
  (err-key (lambda () (filter! 123 '())))
  (err-key (lambda () (string-fold 123 'init "")))
  (err-key (lambda () (string-fold-right 123 'init "")))
  (err-key (lambda () (string-unfold 123 integer->char 1+ 0)))
  (err-key (lambda () (string-unfold (lambda (x) #t) 123 1+ 0)))
  (err-key (lambda () (string-unfold (lambda (x) #t) integer->char 456 0)))
  (err-key (lambda () (string-unfold (lambda (x) #t) integer->char 1+ 0 "" 789)))
  (err-key (lambda () (string-unfold-right 123 integer->char 1+ 0)))
  (err-key (lambda () (string-unfold-right (lambda (x) #t) 123 1+ 0)))
  (err-key (lambda () (string-unfold-right (lambda (x) #t) integer->char 456 0)))
  (err-key (lambda () (string-unfold-right (lambda (x) #t) integer->char 1+ 0 "" 789)))))
(newline)
