(let ((port (open-output-string)))
  (write
   (catch #t
     (lambda ()
       (display "abcd" port)
       (truncate-file port 2)
       (let ((initial (get-output-string port)) (after (ftell port)))
         (seek port 1 SEEK_SET)
         (truncate-file port)
         (list initial after (get-output-string port))))
     (lambda (key . args) key)))
  (newline)
  (close-port port))
