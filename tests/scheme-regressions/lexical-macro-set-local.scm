;; Assignment through a lexical alias must target the caller's binding.
(define (assign operator)
  (let ((x 'before))
    (operator x 'after)
    x))

(write (assign set!))
(newline)
