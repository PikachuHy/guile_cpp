;; Inside quote, the reader dispatches #! before handling it as a comment.
;; The extension consumes the same two terminator characters as the comment.
(read-hash-extend #\!
  (lambda (ch port)
    (read-char port)
    (read-char port)
    'extension))
(let* ((port (open-input-string "'#!!# 42"))
       (quoted (read port))
       (next (read port)))
  (write (list quoted (if (eof-object? next) 'eof next)))
  (newline)
  (close-port port))
(read-hash-extend #\! #f)
