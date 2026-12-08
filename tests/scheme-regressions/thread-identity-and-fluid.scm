;; Requires a thread backend. Joining the worker makes the observations independent
;; of scheduling order.
(define (check-worker)
  (let ((parent (current-thread)) (setting (make-fluid)))
    (fluid-set! setting 'parent)
    (let* ((worker (call-with-new-thread
                    (lambda ()
                      (let ((initial (fluid-ref setting)))
                        (fluid-set! setting 'child)
                        (list (current-thread) initial (fluid-ref setting))))))
           (result (join-thread worker)))
      (list (eq? (car result) worker) (eq? (car result) parent)
            (cadr result) (caddr result) (fluid-ref setting)))))
(write
 (catch #t check-worker
   (lambda (key . args)
     (if (and (eq? key 'system-error) (not (provided? 'threads))
              (= (system-error-errno (cons key args)) ENOSYS))
         'no-thread-backend
         key))))
(newline)
