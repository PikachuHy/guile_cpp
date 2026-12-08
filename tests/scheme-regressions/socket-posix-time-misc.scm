;; Audit Rounds 76-86: Permanent regressions for Socket, POSIX, Time, Load, Regex, Fluids, Misc & Options (F1-F26)

(use-modules (ice-9 regex))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; F5: make-fluid roots default value across GC
(let ((f (make-fluid (string-copy "fluid-default-ok"))))
  (gc)
  (write (list 'f5 (fluid-ref f)))
  (newline))

;; F4 & F25: call-with-new-thread roots result across async/GC + make-mutex 'allow-external-unlock
(let* ((m (make-mutex 'allow-external-unlock))
       (t1 (call-with-new-thread
            (lambda ()
              (lock-mutex m)
              (system-async-mark (lambda () (gc)))
              (string-copy "ephemeral-thread-res"))))
       (res (join-thread t1))
       (unlocked (unlock-mutex m)))
  (write (list 'f4-f25 res unlocked (mutex-locked? m)))
  (newline))

;; F6 & F26.6: load-extension / dynamic-link / setlocale reject embedded #\nul and don't leak dlopen handle
(let ((r1 (err-key (lambda () (load-extension "a\x00b" "init"))))
      (r2 (err-key (lambda () (dynamic-link "a\x00b"))))
      (r3 (err-key (lambda () (setlocale LC_ALL "C\x00x")))))
  (write (list 'f6-nul r1 r2 r3))
  (newline))

;; F11: strftime rejects out-of-range tm fields (prevents libc OOB/UB) & bad slot 9/10 types & lone %
(let* ((bad-mon (err-key (lambda () (strftime "%B" #(0 0 0 1 999999 100 0 0 0 0 "UTC")))))
       (bad-wday (err-key (lambda () (strftime "%A" #(0 0 0 1 0 100 -5 0 0 0 "UTC")))))
       (bad-zone (err-key (lambda () (strftime "%Z" #(0 0 0 1 0 100 0 0 0 0 12345)))))
       (good (strftime "%Y-%m-%d" (gmtime 0))))
  (write (list 'f11 bad-mon bad-wday bad-zone good))
  (newline))

;; F19: search-path finds dotted-filename + extension (foo.bar -> foo.bar.scm) while keeping absolute passthrough!
(let* ((dir "/tmp")
       (stem (string-append "audit_r82_v1.2_" (number->string (getpid))))
       (f (string-append dir "/" stem ".scm")))
  (call-with-output-file f (lambda (p) (display "42\n" p)))
  (let ((found (search-path (list dir) stem '(".scm"))))
    (delete-file f)
    (write (list 'f19 (equal? found f)))
    (newline)))

;; F20 & F21: getproto EOF returns #f + sockaddr round-trip + socketpair send/recv!
(let* ((sa-in (make-socket-address AF_INET INADDR_LOOPBACK 8080))
       (sa-un (make-socket-address AF_UNIX "/tmp/test.sock"))
       (sp (socketpair AF_UNIX SOCK_STREAM 0))
       (sent (send (car sp) "ping" 0))
       (buf (make-string 4 #\x))
       (got (recv! (cdr sp) buf 0))
       (proto-eof (let loop ((n 0))
                    (if (> n 5000) 'too-many
                        (let ((p (getproto)))
                          (if p (loop (+ n 1)) 'eof-false))))))
  (close-port (car sp))
  (close-port (cdr sp))
  (write (list 'f20-f21 (= (sockaddr:fam sa-in) AF_INET) (= (sockaddr:port sa-in) 8080)
               (equal? (sockaddr:path sa-un) "/tmp/test.sock")
               sent got buf proto-eof))
  (newline))

;; F23: usleep returns 0 for small microsecond sleep (nanosleep path)
(write (list 'f23 (usleep 1000)))
(newline)

;; F24: make-regexp strips REG_NOSUB (flag 4) so regexp-exec always populates real match offsets!
(let* ((rx (make-regexp "z" 4))
       (m (regexp-exec rx "xyz")))
  (write (list 'f24 (match:start m) (match:end m)))
  (newline))

;; F26.4: primitive-exit rejects invalid argument types cleanly with wrong-type-arg!
(write (list 'f26-exit (err-key (lambda () (primitive-exit "bad")))))
(newline)
