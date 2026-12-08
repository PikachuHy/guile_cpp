;; Reproduces: Pre-unwind handlers (`lazy-catch` / `with-throw-handler`) losing all
;;             native ARM64 JIT frames on error throw (src/jit_arm64.cpp:225, 4300)
;;
;; When a side-effecting JIT cluster throws an error inside `jit_slow_op_c` (e.g.
;; division by zero or out-of-range vector index), `jit_slow_op_c` catches `SchemeThrow`
;; into `ctx.pending_exc`, unwinds all native ARM64 frames (`j4 -> j3 -> j2 -> j1`) out
;; of `jit_invoke`, and only then rethrows — so pre-unwind `lazy-catch` sees `#f` (or
;; 0 JIT frames) from `(make-stack #t)`, whereas `--no-jit` sees all 4 frames!

(define side-vec (make-vector 1 0))
(define (j4 x) (vector-set! side-vec 0 1) (/ 100 x))
(define (j3 x) (+ 1 (j4 x)))
(define (j2 x) (+ 1 (j3 x)))
(define (j1 x) (+ 1 (j2 x)))

;; Warm up > 20 times so j1..j4 compile into an ARM64 JIT cluster
(let lp ((i 1))
  (if (< i 25)
      (begin (j1 i) (lp (+ i 1)))))

(define has-live-frames
  (start-stack 'jit-err-stack
    (catch 'captured
      (lambda ()
        (lazy-catch 'numerical-overflow
          (lambda () (j1 0))
          (lambda (k . a)
            (let ((st (make-stack #t)))
              (throw 'captured
                     (and (stack? st)
                          (>= (stack-length st) 4)
                          (let lp ((i 0))
                            (if (= i (stack-length st))
                                #f
                                (or (eq? (frame-procedure (stack-ref st i)) j3)
                                    (lp (+ i 1)))))))))))
      (lambda (k val) val))))

(write has-live-frames)
(newline)
