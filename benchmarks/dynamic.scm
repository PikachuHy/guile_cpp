; dynamic -- dynamic-wind entry/exit cost with call/cc escapes.
(define (count-to n)
  (let loop ((i 0) (acc 0))
    (if (= i n)
        acc
        (loop (+ i 1)
              (+ acc
                 (call/cc
                  (lambda (k)
                    (dynamic-wind
                      (lambda () #f)
                      (lambda () (if (even? i) (k 1) 1))
                      (lambda () #f)))))))))
(display (count-to 200000)) (newline)
