(let* ((path (string-copy "/tmp/guile-pushback-XXXXXX"))
       (port (mkstemp! path)))
  (delete-file path)
  (dynamic-wind
    (lambda () #t)
    (lambda ()
      (display "abcd" port)
      (force-output port)
      (seek port 0 SEEK_SET)
      (read-char port)
      ;; The pushed-back character deliberately differs from the byte on disk.
      (unread-char #\Z port)
      (write (catch 'wrong-type-arg
               (lambda () (truncate-file port 'four) 'accepted)
               (lambda (key . args) key))) (newline)
      (write (read-char port)) (newline)
      (write (read-char port)) (newline))
    (lambda () (close-port port))))
