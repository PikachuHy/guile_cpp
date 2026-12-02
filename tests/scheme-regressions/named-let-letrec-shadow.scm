(define (run)
  ;; The recursion introduced by named let is independent of this binding.
  (let ((letrec (lambda args 99)))
    (let loop ((n 2))
      (if (zero? n) 0 (+ 1 (loop (- n 1)))))))

(write (catch 'unbound-variable run (lambda (key . args) key))) (newline)
