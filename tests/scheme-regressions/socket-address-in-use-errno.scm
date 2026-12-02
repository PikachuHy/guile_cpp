;; A bind error handler needs the platform errno without assuming its number.
(write (catch 'unbound-variable
         (lambda () (and (integer? EADDRINUSE) (string? (strerror EADDRINUSE))))
         (lambda (key . args) key)))
(newline)
