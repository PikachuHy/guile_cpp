(define (worker-result handler)
  (let ((err (open-output-string)))
    (let ((value (with-error-to-port err
                   (lambda ()
                     (join-thread
                      (call-with-new-thread (lambda () (throw 'first)) handler))))))
      (list value (> (string-length (get-output-string err)) 0)))))

(write (list (worker-result (lambda args 'handled))
             (worker-result (lambda args (throw 'second)))))
(newline)
