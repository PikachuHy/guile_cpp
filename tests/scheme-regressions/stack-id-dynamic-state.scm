(debug-enable 'debug)
(define outside (make-dynamic-state))

;; Changing fluid bindings inside a stack should preserve its identity.
(write
 (start-stack 'outer
   (let* ((before (stack-id #t))
          (during (with-dynamic-state outside (lambda () (stack-id #t))))
          (after (stack-id #t)))
     (list before during after))))
(newline)
