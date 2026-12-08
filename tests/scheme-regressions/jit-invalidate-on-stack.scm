;; Regression: invalidating a JIT cluster while it is actively executing on the call stack,
;; plus lazy redispatch of cached CompactClosure entries and cascading ExternalJit invalidation.
(define helper (lambda (x) (+ x 10)))

(define (driver n)
  (let lp ((i 0) (acc 0))
    (if (= i n) acc
        (lp (+ i 1) (+ acc (helper i))))))

;; 1. Heat up driver & helper so both are JIT-compiled
(define r1 (driver 30))

;; 2. Redefine helper mid-execution while driver is actively on the JIT stack!
(define flip-count 0)
(define (on-stack-test n)
  (let lp ((i 0) (acc 0))
    (if (= i n) acc
        (begin
          (if (= i 15)
              (begin
                (set! flip-count (+ flip-count 1))
                (set! helper (lambda (x) (* x 3)))))
          (lp (+ i 1) (+ acc (helper i)))))))

;; Warm up with initial helper (+ x 10)
(define r2 (on-stack-test 10))
;; Now cross i=15 so helper mutates WHILE on-stack-test is active on the JIT stack
(define r3 (on-stack-test 25))
;; Subsequent call uses new helper (* x 3)
(define r4 (driver 10))

;; 3. Cached CompactClosure pointing to invalidated cluster must lazily redispatch
(define factor 1)
(define (make-adder k)
  (lambda (x) (+ x k (helper 0))))
(define (apply-many f n)
  (let lp ((i 0) (s 0))
    (if (= i n) s (lp (+ i 1) (+ s (f i))))))

(define cached-fn (make-adder 5))
(define r5 (apply-many cached-fn 30)) ; caches fast_entry in cached-fn
(set! helper (lambda (x) (+ x 100)))  ; invalidates cluster & patches fast_entry -> redispatch
(gc)
(define r6 (apply-many cached-fn 30)) ; must redispatch cleanly and see helper(0)=100!

(write (list r1 r2 r3 r4 flip-count r5 r6))
(newline)
