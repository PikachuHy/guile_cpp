(define (truncate-result object)
  (catch #t
    (lambda () (truncate-file object -1) 'accepted)
    (lambda (key . args)
      (if (eq? key 'system-error)
          (list key (= EINVAL (system-error-errno (cons key args))))
          key))))

(let* ((path (string-copy "/tmp/guile-truncate-errno-XXXXXX"))
       (port (mkstemp! path)))
  (delete-file path)
  (dynamic-wind
    (lambda () #t)
    (lambda ()
      (let* ((by-port (truncate-result port))
             (by-descriptor (truncate-result (fileno port))))
        (write (list by-port by-descriptor)) (newline)))
    (lambda () (close-port port))))
