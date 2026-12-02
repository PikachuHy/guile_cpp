;; Regression: map/for-each immune to mid-callback rebind of reverse + upfront validation.
(define orig-reverse reverse)
(define (run-map go)
  (if go
      (map (lambda (x) (set! reverse (lambda (l) 'hijacked)) x) '(1 2))
      0))
(run-map #f)
(define r1 (run-map #t))
(set! reverse orig-reverse)

(define r2 (catch 'wrong-type-arg (lambda () (map 42 '())) (lambda (k . a) k)))
(define ran #f)
(catch #t (lambda () (map (lambda (x y) (set! ran #t) (+ x y)) '(1) '(1 2))) (lambda _ #f))

(write (list r1 r2 ran)) (newline)
