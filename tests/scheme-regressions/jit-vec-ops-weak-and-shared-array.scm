;; Regression: ARM64 JIT SLOW_VEC_REF and SLOW_VEC_SET must accept weak vectors
;; and 1D zero-origin shared arrays just like CEK, Bytecode VM, and GNU Guile 1.8.8.
(use-modules (ice-9 weak-vector))

(define (loop-vec-mutate! v idx val)
  (let lp ((k 0))
    (if (< k 4)
        (begin
          (vector-set! v idx val)
          (lp (+ k 1)))
        (vector-ref v idx))))

(define (run-case thunk)
  (catch #t thunk (lambda (key . args) (list 'err key))))

(let* ((wv1 (make-weak-vector 3 'init))
       (wv2 (make-weak-vector 3 'init))
       (backing (vector 10 20 30))
       (sa1 (make-shared-array backing (lambda (i) (list (- 2 i))) 3))
       (sa2 (make-shared-array wv2 (lambda (i) (list i)) 3)))
  ;; Warm up on a plain vector so loop-vec-mutate! is JIT-compiled
  (loop-vec-mutate! (vector 1 2 3) 0 9)
  (let ((r1 (run-case (lambda () (loop-vec-mutate! wv1 1 'kept))))
        (r2 (run-case (lambda ()
                        (let ((x (loop-vec-mutate! sa1 0 99)))
                          (list x (vector->list backing))))))
        (r3 (run-case (lambda () (loop-vec-mutate! sa2 2 'via-shared)))))
    (write (list r1 r2 r3))
    (newline)))
