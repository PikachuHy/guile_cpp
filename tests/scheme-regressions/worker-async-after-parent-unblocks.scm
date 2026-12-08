;; Check delivery after the worker has joined and the parent has unblocked.
(define (delivery-count parent-scope)
  (let ((delivered 0))
    (parent-scope
     (lambda ()
       (join-thread
        (call-with-new-thread
         (lambda ()
           (call-with-blocked-asyncs
            (lambda ()
              (system-async-mark (lambda () (set! delivered (+ delivered 1)))))))))))
    delivered))

(write (list (delivery-count (lambda (thunk) (thunk)))
             (delivery-count call-with-blocked-asyncs)))
(newline)
