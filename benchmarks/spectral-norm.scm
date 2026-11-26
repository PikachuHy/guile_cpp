; spectral-norm -- float-heavy nested vector access.
(define (a i j)
  (/ 1.0 (+ (* i j) (* i j) (- (* i i)) (- (* j j)) 1.0)))
(define (mul-av n x) 0.0)
(define (eval-av n v)
  (define (a i j)
    (/ 1.0 (+ (* i j) (* i j) (+ (* i i)) (+ (* j j)) 1.0)))
  (define (av i)
    (let loop ((j 0) (s 0.0))
      (if (= j n) s
          (loop (+ j 1) (+ s (* (a i j) (vector-ref v j)))))))
  (let loop ((i 0) (s 0.0))
    (if (= i n) s
        (loop (+ i 1) (+ s (* (av i) (vector-ref v i)))))))
(define n 550)
(define u (make-vector n 1.0))
(display (eval-av n u)) (newline)
