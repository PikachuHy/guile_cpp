;; Regression: JIT OP_DIV2 side-effect alias bug, run_prepass merge AbsSlot callee identity,
;; and signal-handler rebinding of globals in tail-recursive JIT functions.

;; 1. OP_DIV2 with has_side_effect must clear alias[avs]
(define r-div
  (let ((v (vector 0)))
    (define (f v x y)
      (vector-set! v 0 1)
      (/ x y))
    (do ((i 0 (+ i 1))) ((= i 25)) (f v 10 2))
    (f v 10 2)))

;; 2. Control-flow merge of two immutable letrec bindings ((if c f1 f2) x)
(define r-merge
  (let ()
    (define (make-dispatch)
      (letrec ((f1 (lambda (x) (+ x 1)))
               (f2 (lambda (x) (+ x 100))))
        (lambda (c x)
          ((if c f1 f2) x))))
    (make-dispatch)
    (let ((dispatch (make-dispatch)))
      (do ((i 0 (+ i 1))) ((= i 25)) (dispatch #t 5))
      (list (dispatch #t 5) (dispatch #f 5)))))

;; 3. Tail-recursive JIT function must respect global rebind by a signal handler
(define r-tr-sig
  (let ((old+ +)
        (rebind-done #f))
    (define (g x) x)
    (define (tr n)
      (if (= n 0) (g 1) (tr (- n 1))))
    (do ((i 0 (+ i 1))) ((= i 25)) (tr 5))
    (sigaction SIGUSR1
      (lambda (sig)
        (set! rebind-done #t)
        (set! g (lambda (x) (old+ x 9999)))))
    (kill (getpid) SIGUSR1)
    (let ((res (tr 100)))
      (sigaction SIGUSR1 SIG_DFL)
      (list rebind-done res))))

(write (list r-div r-merge r-tr-sig))
(newline)
