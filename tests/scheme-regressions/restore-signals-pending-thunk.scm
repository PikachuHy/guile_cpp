(define (delivered-after reset?)
  (let ((calls 0))
    (call-with-blocked-asyncs
     (lambda ()
       (system-async-mark (lambda () (set! calls (+ calls 1))))
       (if reset? (restore-signals))))
    calls))

;; Resetting signal dispositions must preserve an unrelated Scheme callback.
(write (delivered-after #f)) (newline)
(write (delivered-after #t)) (newline)
