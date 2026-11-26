; sieve -- prime sieve over a vector (small-integer and vector heavy).
(define (sieve n)
  (let ((v (make-vector (+ n 1) #t)))
    (let loop ((i 2) (count 0))
      (if (> i n)
          count
          (if (vector-ref v i)
              (begin
                (let clear ((j (* i i)))
                  (if (<= j n)
                      (begin (vector-set! v j #f) (clear (+ j i)))))
                (loop (+ i 1) (+ count 1)))
              (loop (+ i 1) count))))))
(display (sieve 2000000)) (newline)
