(use-modules (oop goops))
(define selected (vector #f))
(define (leaf n) (+ n 1))
(define-class <sample> ())
(define-method (+ (x <sample>))
  (if (vector-ref selected 0)
      (set! leaf (lambda (n) (+ n 10))))
  5)

(define (run flag x)
  ((begin (vector-set! flag 0 #t) leaf)
   (+ x)))
(do ((i 0 (+ i 1))) ((= i 40))
  (run selected 0))

;; If the argument runs first it leaves leaf alone. If the operator runs
;; first it has already selected the original leaf when the method runs.
(vector-set! selected 0 #f)
(write (run selected (make <sample>))) (newline)
