(define (run)
  ;; The parameter loop shadows the recursive procedure name in the body.
  (let loop ((loop (lambda (x again) 5)) (again #t))
    (if again (loop 0 #f) 88)))

(write (run)) (newline)
