;; R45: posix.cpp filesystem NUL guards, rename-file arg2, chmod/chown order, closed/string ports

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f #f))
    (lambda (key . args)
      (list 'err key
            (and (pair? args) (car args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (caddr args))))))

;; 1. rename-file arg 2 type error must report position 2 (not 1), and chmod/chown validate arg 1 before arg 2
(write
 (list 'arg-pos
       (let ((r (catch-err (lambda () (rename-file "a" 123)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (chmod 'bad 'bad2)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (chown 'bad 'bad2 'bad3)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))))
(newline)

;; 2. Closed port & string port must throw wrong-type-arg (not system-error EBADF)
(let ((sp (open-input-string "abc"))
      (cp (open-input-file "/dev/null")))
  (close-port cp)
  (write
   (list 'bad-ports
         (cadr (catch-err (lambda () (stat sp))))
         (cadr (catch-err (lambda () (stat cp))))
         (cadr (catch-err (lambda () (chmod sp #o644))))
         (cadr (catch-err (lambda () (chmod cp #o644))))
         (cadr (catch-err (lambda () (chown sp -1 -1))))
         (cadr (catch-err (lambda () (chown cp -1 -1))))
         (cadr (catch-err (lambda () (dup->fdes sp))))
         (cadr (catch-err (lambda () (dup->fdes cp))))
         (cadr (catch-err (lambda () (dup2 sp 99))))
         (cadr (catch-err (lambda () (fcntl sp F_GETFL))))
         (cadr (catch-err (lambda () (fcntl cp F_GETFL)))))))
(newline)

;; 3. Embedded NUL in path strings must throw misc-error instead of truncating at NUL
(let ((orig-cwd (getcwd))
      (nul-devnull (string-append "/dev/null" (string #\nul) "ignored"))
      (nul-tmp (string-append "/tmp" (string #\nul) "ignored"))
      (nul-bad (string-append "/tmp/no-such-r45-dir/x" (string #\nul) "y")))
  (write
   (list 'fs-nul
         (list (cadr (catch-err (lambda () (stat nul-devnull))))
               (cadr (catch-err (lambda () (lstat nul-devnull))))
               (cadr (catch-err (lambda () (access? nul-devnull F_OK))))
               (cadr (catch-err (lambda () (canonicalize-path nul-devnull))))
               (cadr (catch-err (lambda () (let ((d (opendir nul-tmp))) (closedir d) 'opened))))
               (cadr (catch-err (lambda () (let ((fd (open-fdes nul-devnull O_RDONLY))) (close-fdes fd) 'opened))))
               (cadr (catch-err (lambda () (chdir nul-tmp))))
               (cadr (catch-err (lambda () (delete-file nul-bad))))
               (cadr (catch-err (lambda () (mkdir nul-bad))))
               (cadr (catch-err (lambda () (rmdir nul-bad))))
               (cadr (catch-err (lambda () (rename-file nul-bad "/tmp/no-such-r45-dir/z"))))
               (cadr (catch-err (lambda () (rename-file "/tmp/no-such-r45-dir/z" nul-bad))))
               (cadr (catch-err (lambda () (link nul-bad "/tmp/no-such-r45-dir/z"))))
               (cadr (catch-err (lambda () (symlink nul-bad "/tmp/no-such-r45-dir/z"))))
               (cadr (catch-err (lambda () (readlink nul-bad))))
               (cadr (catch-err (lambda () (copy-file nul-bad "/tmp/no-such-r45-dir/z"))))
               (cadr (catch-err (lambda () (utime nul-bad))))
               (cadr (catch-err (lambda () (mkstemp! (string-copy (string-append "/tmp/no-such-r45-dir/t-XXXXXX" (string #\nul) "z")))))))))
  (chdir orig-cwd))
(newline)
