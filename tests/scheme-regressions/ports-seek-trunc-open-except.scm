;; Review Round 37: seek arg order, truncate-file ESPIPE, open-file "rw"/empty mode, close-all-ports-except validation

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr margs data))))

;; 1. seek must validate arg 1 (port or fd) before arg 2 (offset)
(let ((e (err-info (lambda () (seek 'bad-target 'bad-off 'bad-whence)))))
  (write (list 'seek-arg-order (car e) (cadr e) (car (caddr e)))))
(newline)

;; 2. truncate-file on non-seekable raw pipe fd without length must report ESPIPE (not EINVAL)
(let* ((pp (pipe))
       (r-fd (fileno (car pp)))
       (e (err-info (lambda () (truncate-file r-fd)))))
  (close-port (car pp))
  (close-port (cdr pp))
  (write (list 'truncate-pipe-errno (car e) (equal? (car (cadddr e)) ESPIPE))))
(newline)

;; 3. open-file with "rw" must open O_RDWR (readable & writable), and empty mode must fail
(let* ((tmp (string-append "/tmp/guile_r37_" (number->string (getpid)) ".tmp"))
       (p (open-file tmp "rw")))
  (display "hi" p)
  (seek p 0 SEEK_SET)
  (let ((c1 (read-char p))
        (c2 (read-char p))
        (e-empty (car (err-info (lambda () (open-file tmp ""))))))
    (close-port p)
    (delete-file tmp)
    (write (list 'open-file-mode c1 c2 e-empty))))
(newline)

;; 4. close-all-ports-except must validate non-port args BEFORE closing any port
(let ((out (open-output-string)))
  (let ((e (car (err-info (lambda () (close-all-ports-except 'not-a-port))))))
    (let ((still-open (not (port-closed? out))))
      (close-port out)
      (write (list 'close-except-validation e still-open)))))
(newline)

;; 5. primitive-move->fdes negative target fd must fail with system-error
(let* ((pp (pipe))
       (e (car (err-info (lambda () (primitive-move->fdes (car pp) -1))))))
  (close-port (car pp))
  (close-port (cdr pp))
  (write (list 'move-fdes-neg e)))
(newline)
