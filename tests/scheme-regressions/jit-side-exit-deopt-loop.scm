;; Regression: explicit mid-function JIT side-exit deoptimization (OSR) on
;; side-effecting loops (backward OP_JUMP and tail-recursive CallKind::Self)
;; when a signal handler rebinds `+` mid-loop. Side effects must execute EXACTLY
;; once per iteration (zero replay) and the remaining iterations must use the new `+`.

(define orig-+ +)

;; 1. Side-effecting named-let loop (backward OP_JUMP) with mid-loop `+` rebind
(define (test-jump-loop-deopt)
  (let ((v (vector 0))
        (rebound #f))
    (define (run n)
      (let loop ((i 0) (acc 0))
        (if (= i n)
            (list acc (vector-ref v 0))
            (begin
              (vector-set! v 0 (orig-+ (vector-ref v 0) 1))
              (if (= i 30) (raise SIGUSR1))
              (loop (orig-+ i 1) (+ acc 1))))))
    ;; Warm up JIT cleanly
    (run 5)
    (vector-set! v 0 0)
    (dynamic-wind
      (lambda ()
        (sigaction SIGUSR1
                   (lambda (sig)
                     (set! rebound #t)
                     (set! + (lambda (a b) (orig-+ a b 10))))))
      (lambda ()
        (let ((res (run 60)))
          (list res rebound)))
      (lambda ()
        (set! + orig-+)
        (sigaction SIGUSR1 #f)))))

;; 2. Side-effecting tail-recursive self-call (CallKind::Self) with mid-loop `+` rebind
(define (test-tail-self-deopt)
  (let ((v (vector 0)))
    (define (rec i n acc)
      (if (= i n)
          (list acc (vector-ref v 0))
          (begin
            (vector-set! v 0 (orig-+ (vector-ref v 0) 1))
            (if (= i 25) (raise SIGUSR1))
            (rec (orig-+ i 1) n (+ acc 1)))))
    (rec 0 5 0)
    (vector-set! v 0 0)
    (dynamic-wind
      (lambda ()
        (sigaction SIGUSR1
                   (lambda (sig)
                     (set! + (lambda (a b) (orig-+ a b 5))))))
      (lambda () (rec 0 50 0))
      (lambda ()
        (set! + orig-+)
        (sigaction SIGUSR1 #f)))))

;; 3. Non-tail JIT caller invoking side-effecting JIT loop callee that deopts mid-loop
(define (test-nested-callee-deopt)
  (let ((v (vector 0)))
    (define (inner n)
      (let loop ((i 0) (acc 0))
        (if (= i n)
            acc
            (begin
              (vector-set! v 0 (orig-+ (vector-ref v 0) 1))
              (if (= i 10) (raise SIGUSR1))
              (loop (orig-+ i 1) (+ acc 1))))))
    (define (outer n)
      (let ((a (inner n)))
        (list a (vector-ref v 0))))
    (outer 3)
    (vector-set! v 0 0)
    (dynamic-wind
      (lambda ()
        (sigaction SIGUSR1
                   (lambda (sig)
                     (set! + (lambda (a b) (orig-+ a b 100))))))
      (lambda () (outer 20))
      (lambda ()
        (set! + orig-+)
        (sigaction SIGUSR1 #f)))))

;; 4. Spilled Frame-Mode side-effecting loop (> 7 live locals so slots 7..9 live on JIT stack!)
(define (test-spilled-frame-deopt)
  (let ((v (vector 0)))
    (define (run n)
      (let ((k1 1) (k2 2) (k3 3) (k4 4) (k5 5) (k6 6) (k7 7) (k8 8))
        (let loop ((i 0) (acc 0))
          (if (= i n)
              (list acc (vector-ref v 0) (orig-+ k1 k2 k3 k4 k5 k6 k7 k8))
              (begin
                (vector-set! v 0 (orig-+ (vector-ref v 0) 1))
                (if (= i 15) (raise SIGUSR1))
                (loop (orig-+ i 1) (+ acc 1)))))))
    (run 3)
    (vector-set! v 0 0)
    (dynamic-wind
      (lambda ()
        (sigaction SIGUSR1
                   (lambda (sig)
                     (set! + (lambda (a b) (orig-+ a b 7))))))
      (lambda () (run 30))
      (lambda ()
        (set! + orig-+)
        (sigaction SIGUSR1 #f)))))

(let* ((r1 (test-jump-loop-deopt))
       (r2 (test-tail-self-deopt))
       (r3 (test-nested-callee-deopt))
       (r4 (test-spilled-frame-deopt))
       ;; Verify side-effect counts are exact and + was genuinely observed mid-loop!
       (c1 (cadr (car r1)))
       (acc1 (car (car r1)))
       (c2 (cadr r2))
       (acc2 (car r2))
       (c3 (cadr r3))
       (acc3 (car r3))
       (acc4 (car r4))
       (c4 (cadr r4))
       (ksum4 (caddr r4)))
  (write (list (= c1 60) (> acc1 60) (cadr r1)
               (= c2 50) (> acc2 50)
               (= c3 20) (> acc3 20)
               (= c4 30) (> acc4 30) (= ksum4 36)))
  (newline))
