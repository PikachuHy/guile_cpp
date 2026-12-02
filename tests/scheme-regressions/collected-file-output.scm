(use-modules (ice-9 weak-vector))

;; Keep a reader on the same regular file after removing its directory entry.
(define name (string-copy "collected-output-XXXXXX"))
(define writer (mkstemp! name))
(define reader (open-input-file name))
(delete-file name)
(define writers (weak-vector writer))
(setvbuf writer _IOFBF)
(display "saved" writer)
(set! writer #f)

(do ((i 0 (+ i 1))) ((= i 5)) (gc))
(write (not (vector-ref writers 0))) (newline)
(let ((value (read reader)))
  (write (if (eof-object? value) 'empty value)) (newline))
(close-port reader)
