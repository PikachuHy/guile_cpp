(define (render template)
  (catch #t
    (lambda () (simple-format #f template))
    (lambda (key . args) key)))

(write (map render '("end~" "end~~" "end~~~")))
(newline)
