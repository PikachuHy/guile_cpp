(defmacro literal () 42)
(define (run begin) (literal))
(define (bump n) (+ n 1))

;; The caller's local procedure named begin never appears in the macro.
(write (run bump)) (newline)
(write (run bump)) (newline)
(write (run bump)) (newline)
