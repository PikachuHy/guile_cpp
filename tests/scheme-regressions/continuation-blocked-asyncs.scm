;; Re-enter a completed blocked extent once. Unblocking one level must
;; succeed on both visits, even after the original invocation returns.
(let ((resume #f))
  (call-with-blocked-asyncs
   (lambda ()
     (call/cc (lambda (k) (set! resume k)))
     (write (catch 'misc-error
              (lambda () (call-with-unblocked-asyncs (lambda () 'blocked)))
              (lambda (key . args) key)))
     (newline)))
  (if resume
      (let ((k resume))
        (set! resume #f)
        (k 'again))))
