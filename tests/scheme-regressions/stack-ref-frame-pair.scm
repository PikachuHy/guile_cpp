(debug-enable 'debug)

(let* ((stack (call/cc (lambda (k) (make-stack k))))
       (frame (stack-ref stack 0)))
  (write (list (frame? frame)
               (pair? frame)
               (and (pair? frame) (eq? (car frame) stack) (equal? (cdr frame) 0))))
  (newline))
