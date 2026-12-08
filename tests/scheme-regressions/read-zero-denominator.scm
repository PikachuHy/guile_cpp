(define (result thunk)
  (catch #t thunk (lambda (key . args) key)))

(define (read-text text)
  (result (lambda ()
            (let ((v (call-with-input-string text read)))
              (if (symbol? v) 'symbol v)))))

;; An invalid number token and a fraction with a zero denominator differ.
(write (map (lambda (s) (result (lambda () (string->number s))))
            '("3/2" "4/x" "1/0" "#i1/0")))
(newline)
(write (map read-text '("3/2" "4/x" "1/0" "#i1/0")))
(newline)
