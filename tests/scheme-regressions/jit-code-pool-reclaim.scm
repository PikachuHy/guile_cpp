;; Stress test: JIT code pool reclamation across thousands of redefinitions & re-compilations.
;; Must reclaim zombie clusters on GC without exhausting the code pool or corrupting memory.
(define target (lambda (x) (+ x 1)))
(define (caller n)
  (let lp ((i 0) (acc 0))
    (if (= i n) acc (lp (+ i 1) (+ acc (target i))))))

(define sum-check 0)
(let lp ((k 0))
  (if (< k 3000)
      (begin
        (set! target (eval `(lambda (x) (+ x ,k)) (interaction-environment)))
        ;; Heat up target & caller enough to trigger JIT compilation
        (set! sum-check (+ sum-check (caller 20)))
        (if (= (remainder k 250) 0) (gc))
        (lp (+ k 1)))))

;; Final call after 3000 redefinitions must still execute accurately
(set! target (lambda (x) (* x 2)))
(define final-res (caller 50))
(write (list sum-check final-res))
(newline)
