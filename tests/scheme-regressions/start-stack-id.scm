(debug-enable 'debug)

(write (start-stack 'outer
         (let* ((before (stack-id #t))
                (inside (start-stack 'inner (stack-id #t)))
                (after (stack-id #t)))
           (list before inside after))))
(newline)
