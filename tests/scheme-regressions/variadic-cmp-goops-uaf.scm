;; Audit Round 4 regression: variadic = / < / <= / > / >= / + / - / * / / GOOPS generic
;; dispatch on the LAST argument while growing the bytecode VM stack must not UAF `a`!
;; Fixed via strong RAII type `SafeArgSpan`.

(use-modules (oop goops))

(define-class <uaf-num> ()
  (v #:init-keyword #:v #:accessor uaf-v))

(define (grow-stack n)
  (if (= n 0) 0 (+ 1 (grow-stack (- n 1)))))

(define-method (= (a <real>) (b <uaf-num>)) (grow-stack 1500) (= a (uaf-v b)))
(define-method (< (a <real>) (b <uaf-num>)) (grow-stack 1500) (< a (uaf-v b)))
(define-method (<= (a <real>) (b <uaf-num>)) (grow-stack 1500) (<= a (uaf-v b)))
(define-method (> (a <real>) (b <uaf-num>)) (grow-stack 1500) (> a (uaf-v b)))
(define-method (>= (a <real>) (b <uaf-num>)) (grow-stack 1500) (>= a (uaf-v b)))
(define-method (+ (a <real>) (b <uaf-num>)) (grow-stack 1500) (+ a (uaf-v b)))

(let ((u1 (make <uaf-num> #:v 1))
      (u3 (make <uaf-num> #:v 3))
      (u0 (make <uaf-num> #:v 0)))
  (write (list
           (= 1 1 u1)
           (= 1 1 u3)
           (< 1 2 u3)
           (<= 1 3 u3)
           (> 5 2 u0)
           (>= 5 3 u3)
           (+ 1 2 u3)))
  (newline))
