;; A hook that produces an unspecified value supplies no replacement datum.
(read-hash-extend #\! (lambda (ch port) (if #f #f)))
(let* ((port (open-input-string "#! comment !# 17 18"))
       (a (read port))
       (b (read port)))
  (write (list (if (unspecified? a) 'unspecified a) b))
  (newline)
  (close-port port))
(read-hash-extend #\! #f)
