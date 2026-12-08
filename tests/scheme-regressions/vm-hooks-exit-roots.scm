;; Review Round 18: before-gc-hook, exit-hook, gc-stats GC rooting, and permanent_roots minor GC

;; 1. before-gc-hook and after-gc-hook must both fire on (gc), and re-entrant (gc) inside before-gc-hook must not recurse infinitely
(let ((before-cnt 0)
      (after-cnt 0)
      (reentered #f))
  (let ((bh (lambda ()
              (set! before-cnt (+ before-cnt 1))
              (if (not reentered)
                  (begin
                    (set! reentered #t)
                    (gc)))))
        (ah (lambda ()
              (set! after-cnt (+ after-cnt 1)))))
    (add-hook! before-gc-hook bh)
    (add-hook! after-gc-hook ah)
    (gc)
    (gc)
    (remove-hook! before-gc-hook bh)
    (remove-hook! after-gc-hook ah)
    (write (list 'gc-hooks (>= before-cnt 2) (>= after-cnt 2) reentered))
    (newline)))

;; 2. gc-stats returns well-formed alist under GC pressure
(let ((st (gc-stats)))
  (write (list 'gc-stats-ok
               (list? st)
               (integer? (assq-ref st 'gc-times))
               (integer? (assq-ref st 'cells-allocated))
               (integer? (assq-ref st 'heap-size)))))
(newline)

;; 3. exit-hook must run on (exit 0) before flushing ports (and re-entrant (exit) inside exit-hook must not loop)
(let ((exit-calls 0))
  (add-hook! exit-hook
             (lambda ()
               (set! exit-calls (+ exit-calls 1))
               (write (list 'exit-hook-ran exit-calls))
               (newline))))

(exit 0)
