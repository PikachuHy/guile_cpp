(use-modules (srfi srfi-13))

(define (observe thunk)
  (catch 'out-of-range thunk
    (lambda (key subr message args irritants)
      (list key irritants))))

;; A start of 3 is outside this two-character string; the omitted end is 2.
(write (list (observe (lambda () (string-map char-upcase "ab" 2)))
             (observe (lambda () (string-map char-upcase "ab" 3)))
             (observe (lambda () (string-index "ab" #\b 3)))))
(newline)
