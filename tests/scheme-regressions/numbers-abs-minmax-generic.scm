;; Review R56:
;; 1. (1+ bad) and (1- bad) report subr "1+" and "1-" (not "+" / "-")
;; 2. Variadic =/< /<=/>/>= with allocating GOOPS generic methods must reload
;;    GC-rooted ap[i] as prev across iterations (no stale pre-GC cur pointer)
;; 3. (abs -0.0) and min/max signed-zero tie-breaking remain consistent with Guile 1.8.8

(use-modules (oop goops))

(define (neg-zero? x) (and (real? x) (inexact? x) (= x 0.0) (< (/ 1.0 x) 0.0)))

(define (err-subr thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k subr . rest) (list 'err k subr))))

;; 1. 1+ and 1- wrong-type-arg subr name
(write (list
  (err-subr (lambda () (1+ "bad")))
  (err-subr (lambda () (1- "bad")))
  (err-subr (lambda () (apply 1+ '("bad"))))
  (err-subr (lambda () (apply 1- '("bad"))))))
(newline)

;; 2. Variadic = and < with GOOPS generic methods + fresh nursery args + GC
(define-class <box-num> ()
  (v #:init-keyword #:v #:accessor bn-v))

(define (churn-gc)
  (let loop ((i 0) (acc '()))
    (if (= i 200) (gc) (loop (+ i 1) (cons (make-string 32 #\x) acc)))))

(define-method (= (a <box-num>) (b <box-num>))
  (churn-gc)
  (= (bn-v a) (bn-v b)))

(define-method (< (a <box-num>) (b <box-num>))
  (churn-gc)
  (< (bn-v a) (bn-v b)))

(write (list
  (= (make <box-num> #:v 10) (make <box-num> #:v 10) (make <box-num> #:v 10))
  (< (make <box-num> #:v 1) (make <box-num> #:v 2) (make <box-num> #:v 3) (make <box-num> #:v 4))
  (< (make <box-num> #:v 1) (make <box-num> #:v 2) (make <box-num> #:v 4) (make <box-num> #:v 3))))
(newline)

;; 3. Guile 1.8.8 consistency for abs -0.0 and min/max signed-zero ties
(write (list
  (neg-zero? (abs -0.0))
  (neg-zero? (apply abs '(-0.0)))
  (neg-zero? (min 0.0 -0.0))
  (neg-zero? (max 0.0 -0.0))))
(newline)
