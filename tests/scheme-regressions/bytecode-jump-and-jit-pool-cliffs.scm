;; Reproduces: Hardcoded bytecode jump-offset cliff & fixed 8 MB JIT code pool ceiling
;;             (src/bytecode.cpp:231-237, src/jit_arm64.cpp:477)
;;
;; Cliff A (Bytecode int16_t patch_jump +-32,767 words):
;;   An untaken `else` branch with 17,000 expressions (~34,000 bytecode words > 32,767)
;;   causes `patch_jump` to fail compilation, silently dropping the entire hot loop
;;   back to the slow CEK tree-walker (~25x-30x slower than 10,000 expressions).
;;
;; Cliff B (ARM64 JIT fixed 8 MB JitCodePool::POOL_SIZE):
;;   Keeping ~2,000 medium-sized compiled closures alive fills the fixed 8 MB `MAP_JIT`
;;   arena. Any hot function defined afterward (`bench-after`) fails `jit_try_compile`
;;   and runs in bytecode VM (~3x-10x slower than identical `bench-before`).

(define (now-us)
  (let ((t (gettimeofday)))
    (+ (* (car t) 1000000) (cdr t))))

;; --- Cliff A: Untaken branch crossing 32,767 bytecode words ---
(define (make-branch-fn n-exprs)
  (let ((dead-branch
         (let lp ((i 0) (acc '()))
           (if (= i n-exprs)
               (cons 'begin (cons 0 acc))
               (lp (+ i 1) (cons 1 acc))))))
    (eval `(lambda (iters take-fast)
             (let lp ((i 0) (s 0))
               (if (= i iters)
                   s
                   (lp (+ i 1) (+ s (if take-fast 1 ,dead-branch))))))
          (interaction-environment))))

(define fn-under-32k (make-branch-fn 10000))
(define fn-over-32k  (make-branch-fn 17000))
(fn-under-32k 10 #t)
(fn-over-32k  10 #t)

(define a0 (now-us))
(fn-under-32k 150000 #t)
(define time-under (max 1 (- (now-us) a0)))

(define a1 (now-us))
(fn-over-32k 150000 #t)
(define time-over (- (now-us) a1))

(define no-jump-cliff (< time-over (* 4 (max 1000 time-under))))

;; --- Cliff B: Fixed 8 MB JIT code pool saturation ---
(define jit-fn-template
  (let ((body-ops
         (let lp ((i 0) (e 'acc))
           (if (= i 25) e (lp (+ i 1) (list '* e 'x))))))
    (list 'lambda '(iters x)
          (list 'let 'lp '((n iters) (acc 1))
                (list 'if '(= n 0) 'acc
                      (list 'lp '(- n 1) body-ops))))))

(define bench-before (eval (copy-tree jit-fn-template) (interaction-environment)))
(bench-before 10 1)
(bench-before 10 1)
(define b0 (now-us))
(bench-before 120000 1)
(define time-before-pool-full (max 1 (- (now-us) b0)))

;; Hold 2,000 compiled closures alive so GC cannot reclaim their JitClusters
(define live-closures (make-vector 2000 #f))
(let lp ((k 0))
  (if (< k 2000)
      (let ((f (eval (copy-tree jit-fn-template) (interaction-environment))))
        (vector-set! live-closures k f)
        (f 1 1)
        (f 1 1)
        (lp (+ k 1)))))

(define bench-after (eval (copy-tree jit-fn-template) (interaction-environment)))
(bench-after 10 1)
(bench-after 10 1)
(define b1 (now-us))
(bench-after 120000 1)
(define time-after-pool-full (- (now-us) b1))

(define no-jit-pool-cliff (< time-after-pool-full (* 2 (max 1500 time-before-pool-full))))

;; Keep live-closures referenced past measurement so GC does not sweep them early
(if (not (procedure? (vector-ref live-closures 0))) (error "unreachable"))

(write (list no-jump-cliff no-jit-pool-cliff))
(newline)
