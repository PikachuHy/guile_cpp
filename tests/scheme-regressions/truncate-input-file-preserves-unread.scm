(let* ((path (string-copy "/tmp/guile-input-truncate-XXXXXX"))
       (out (mkstemp! path)))
  (display "abcd" out)
  (close-port out)
  (let ((in (open-input-file path)))
    (delete-file path)
    (dynamic-wind
      (lambda () #t)
      (lambda ()
        (read-char in)
        (unread-char #\Z in)
        ;; The length is valid, but IN is open for reading only.
        (let* ((status (catch #t
                         (lambda () (truncate-file in 2) 'accepted)
                         (lambda (key . args) key)))
               (next (read-char in))
               (after (read-char in)))
          (write (list status next after)) (newline)))
      (lambda () (close-port in)))))
