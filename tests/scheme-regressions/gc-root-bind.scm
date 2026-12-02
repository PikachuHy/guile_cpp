;; Latent: the @bind implementation keeps fresh symbols and saved values only
;; in heap std::vectors while it allocates. Meant to fail under GC stress.
(define x 1)
(define y 2)
(define (churn n)
  (if (> n 0) (begin (make-vector 10 (cons n n)) (string-append "a" "b") (churn (- n 1)))))
(define (go i bad)
  (if (= i 2000) bad
      (go (+ i 1)
          (if (equal? (@bind ((x (list i "v")) (y (vector i))) (churn 300) (list x y))
                      (list (list i "v") (vector i)))
              (if (and (= x 1) (= y 2)) bad (+ bad 1))
              (+ bad 1)))))
(write (go 0 0)) (newline)
