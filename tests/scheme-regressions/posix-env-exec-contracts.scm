;; R47: posix.cpp env/exec/userdb NUL guards, setenv/putenv errors, execl* arg pos, environ rooting

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f #f))
    (lambda (key . args)
      (list 'err key
            (and (pair? args) (car args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (caddr args))))))

;; 1. setenv / putenv invalid key errors & NUL checks in getenv/putenv/setenv/environ/system/getpw/getgr
(setenv "R47_TEST_KEY" "hello")
(write
 (list 'env-errors
       (let ((r (catch-err (lambda () (setenv "" "v"))))) (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (unsetenv ""))))) (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (putenv ""))))) (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (putenv "=val"))))) (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (getenv (string-append "R47_TEST_KEY" (string #\nul) "x"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (setenv (string-append "R47_TEST_KEY" (string #\nul) "x") "1")))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (setenv "R47_TEST_KEY" (string-append "val" (string #\nul) "x"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (putenv (string-append "R47_TEST_KEY=1" (string #\nul) "x"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (environ (list (string-append "R47_X=1" (string #\nul) "y")))))))
         (list (car r) (cadr r) (caddr r)))
       ;; environ must remain intact after rejected update
       (equal? (getenv "R47_TEST_KEY") "hello")
       (let ((r (catch-err (lambda () (system (string-append "true" (string #\nul) "x"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (getpw (string-append "root" (string #\nul) "x"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (getgr (string-append "wheel" (string #\nul) "x"))))))
         (list (car r) (cadr r) (caddr r)))))
(newline)

;; 2. execl / execlp / execle NUL guards & exact arg position reporting
(write
 (list 'exec-contracts
       (let ((r (catch-err (lambda () (execl "/bin/true" "true" 123)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (execlp "true" "true" 123)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (execle "/bin/true" '() "true" 123)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (execl (string-append "/bin/true" (string #\nul) "x") "true")))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (execl "/bin/true" (string-append "a" (string #\nul) "b"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (execle "/bin/true" (list (string-append "K=V" (string #\nul) "x")) "true")))))
         (list (car r) (cadr r) (caddr r)))))
(newline)

;; 3. environ GC stress
(write (list 'environ-ok (pair? (environ)) (and (member "R47_TEST_KEY=hello" (environ)) #t)))
(newline)
(setenv "R47_TEST_KEY" #f)
