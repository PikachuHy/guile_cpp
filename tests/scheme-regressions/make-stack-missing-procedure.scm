(debug-enable 'debug)
(define (unused) 0)
(define (inspect k)
  ;; Test both inner and outer cuts on the same nonempty stack.
  (list (stack? (make-stack k))
        (eq? #f (make-stack k unused))
        (eq? #f (make-stack k 0 unused))))

(write (call-with-current-continuation inspect)) (newline)
