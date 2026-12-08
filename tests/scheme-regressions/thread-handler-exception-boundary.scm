;; The worker's handler throws a second key. Its thread barrier handles it.
(define (spawn thunk handler)
  (join-thread (call-with-new-thread thunk handler)))

(let ((err (open-output-string)))
  (let* ((normal (spawn (lambda () (throw 'worker 17))
                        (lambda (key n) n)))
         (escaped (catch 'from-worker-handler
                    (lambda ()
                      (with-error-to-port err
                        (lambda ()
                          (spawn (lambda () (throw 'worker))
                                 (lambda args (throw 'from-worker-handler))))))
                    (lambda args 'caught-by-parent))))
    (write (list normal escaped)) (newline))
  (close-port err))
