(let* ((flushes 0)
       (text "")
       (append-text (lambda (s) (set! text (string-append text s))))
       (out (make-soft-port
             (vector (lambda (c) (append-text (string c))) append-text
                     (lambda () (set! flushes (+ flushes 1))) #f #f)
             "w")))
  (force-output out)
  (let ((before-write flushes))
    (display "abc" out)
    (force-output out)
    (write (list before-write flushes text)) (newline))
  (close-port out))
