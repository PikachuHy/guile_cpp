;; Regression: internal defines shadowing macros & quote in let/lambda/begin bodies.
(defmacro my-mac (x) `(+ ,x 1))
(define (f1 b) (if b (let () (define my-mac (lambda (y) (* y 10))) (my-mac 3)) 0))
(define (f2 b) (if b ((lambda () (define my-mac (lambda (y) (* y 10))) (my-mac 3))) 0))
(define (f3 b) (if b (let ((z 1)) (define my-mac (lambda (y) (* y 10))) (my-mac 3)) 0))
(f1 #f) (f2 #f) (f3 #f)

(define (f-quote b x)
  (let ((getter (lambda () x)))
    (if b
        (let ()
          (define quote (lambda (a) a))
          (quote (set! x 99))
          (getter))
        0)))
(f-quote #f 1)

(write (list (f1 #t) (f2 #t) (f3 #t) (f-quote #t 1))) (newline)
