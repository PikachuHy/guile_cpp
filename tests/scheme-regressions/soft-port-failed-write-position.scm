(define (position-after writer)
  (let* ((reject (lambda args (throw 'write-failed)))
         (out (make-soft-port (vector reject reject #f #f #f) "w")))
    (let* ((status (catch #t (lambda () (writer out) 'accepted)
                         (lambda (key . args) key)))
           (position (list (port-line out) (port-column out))))
      (close-port out)
      (list status position))))

(write (map position-after
            (list (lambda (out) (write-char #\A out))
                  (lambda (out) (write-char #\newline out))
                  (lambda (out) (display "AB" out)))))
(newline)
