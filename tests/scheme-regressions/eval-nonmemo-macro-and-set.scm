;; Regression: non-memoizing macro after internal define must not be memoized,
;; transform_internal_defines must root spliced expressions across GC,
;; and generalized set! must work when target is a macro expanding to (car p).
(use-modules (srfi srfi-17))

(define cnt 0)
(define nm (procedure->macro (lambda (e env) (set! cnt (+ cnt 1)) cnt)))
(define (f-nm) (define a 1) (nm))
(define r1 (list (f-nm) (f-nm) (f-nm)))

(define m1 (procedure->macro (lambda (e env)
  (list 'begin '(define x 1) '(m2) (list 'quote (string-append "hello-" "secret"))))))
(define m2 (procedure->macro (lambda (e env)
  (gc)
  (do ((i 0 (+ i 1))) ((= i 500)) (make-vector 10 99))
  '(define y 2))))
(define r2 (let () (m1)))

(define-macro (head p) `(car ,p))
(define p2 (cons 1 2))
(set! (head p2) 88)

(write (list r1 r2 p2)) (newline)
