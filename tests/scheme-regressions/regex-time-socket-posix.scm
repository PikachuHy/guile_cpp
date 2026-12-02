;; Regression: make-regexp preserving REG_EXTENDED with flags, strftime buffer growth,
;; strptime escaped %%s, localtime/gmtime checks, SO_LINGER (0 . N), basename, and mkstemp!.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. make-regexp keeps REG_EXTENDED when regexp/icase or regexp/newline is passed
(define r-regex
  (list (and (regexp-exec (make-regexp "foo|bar" regexp/icase) "FOO") #t)
        (and (regexp-exec (make-regexp "a+" regexp/newline) "aaa") #t)))

;; 2. strftime long output (>1024), 9-elem tm rejection, strptime escaped %%s, localtime bad zone
(define r-time
  (list (string-length (strftime (make-string 1200 #\a) (gmtime 0)))
        (symbol? (err-key (lambda () (strftime "%Y" #(0 0 0 1 0 100 0 0 0)))))
        (let ((r (strptime "%%s %Y" "%s 2020")))
          (list (tm:year (car r)) (tm:mday (car r))))
        (symbol? (err-key (lambda () (localtime 0 123))))))

;; 3. setsockopt / getsockopt SO_LINGER with (0 . 5) keeps linger OFF
(define r-linger
  (let ((s (socket PF_INET SOCK_STREAM 0)))
    (setsockopt s SOL_SOCKET SO_LINGER (cons 0 5))
    (let ((r (getsockopt s SOL_SOCKET SO_LINGER)))
      (close s)
      (and (pair? r) (or (eqv? (car r) 0) (eq? (car r) #f))))))

;; 4. basename "/" "/" and non-string suffix, mkstemp! read-only string
(define r-posix
  (list (basename "/" "/")
        (symbol? (err-key (lambda () (basename "/a/b" 123))))
        (symbol? (err-key (lambda () (mkstemp! (substring/read-only "tmpXXXXXX" 0)))))))

(write (list r-regex r-time r-linger r-posix))
(newline)
