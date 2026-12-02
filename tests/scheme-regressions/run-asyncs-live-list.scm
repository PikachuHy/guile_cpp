(define events '())
(define (record name) (set! events (cons name events)))
(define original (async (lambda () (record 'original))))
(define replacement (async (lambda () (record 'replacement))))
(define tasks #f)
(define first
  (async (lambda ()
           (record 'first)
           (set-car! (cdr tasks) replacement))))

(set! tasks (list first original))
(for-each async-mark (list first original replacement))
(run-asyncs tasks)
(record 'after)
;; Only the task skipped on the first pass should still be marked.
(run-asyncs (list original replacement))
(write (reverse events)) (newline)
