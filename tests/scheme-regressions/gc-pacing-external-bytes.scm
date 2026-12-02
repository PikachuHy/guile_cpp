;; GC pacing must account for payload bytes (bignum limbs, string buffers),
;; not only object counts. ~600 MB of short-lived garbage in large objects
;; currently never triggers a collection, so RSS grows to ~600 MB.
(define (gc-count) (cdr (assq 'gc-times (gc-stats))))
(define before (gc-count))
(define (churn n) (let loop ((i 0)) (if (< i n) (begin (ash 1 8000000) (loop (+ i 1))))))
(churn 300)
(define (churn-str n) (let loop ((i 0)) (if (< i n) (begin (make-string 1000000 #\a) (loop (+ i 1))))))
(churn-str 300)
(write (> (gc-count) before)) (newline)
