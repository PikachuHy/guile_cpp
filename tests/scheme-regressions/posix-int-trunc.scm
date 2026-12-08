;; R46: posix.cpp 32-bit int / mode_t / uid_t / gid_t / pid_t / unsigned truncation guards

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f))
    (lambda (key . args)
      (list 'err key (and (pair? args) (car args))))))

(define big32 (expt 2 32))
(define big16 (expt 2 16))

;; 1. fd / mode / flags / access? / stat / umask / open-fdes / dup / fcntl / fsync truncation
(write
 (list 'fs-int-trunc
       (catch-err (lambda () (stat big32)))
       (catch-err (lambda () (chmod big32 #o644)))
       (catch-err (lambda () (chmod "/dev/null" (+ #o666 big32))))
       (catch-err (lambda () (chown big32 -1 -1)))
       (catch-err (lambda () (chown "/dev/null" big32 -1)))
       (catch-err (lambda () (chown "/dev/null" -1 big32)))
       (catch-err (lambda () (umask (+ #o022 big32))))
       (catch-err (lambda () (mkdir "/tmp/no-such-r46-dir/x" (+ #o755 big32))))
       (catch-err (lambda () (access? "/dev/null" (+ F_OK big32))))
       (catch-err (lambda () (open-fdes "/dev/null" (+ O_RDONLY big32))))
       (catch-err (lambda () (open-fdes "/dev/null" O_RDONLY (+ #o666 big32))))
       (catch-err (lambda () (close-fdes big32)))
       (catch-err (lambda () (dup->fdes big32)))
       (catch-err (lambda () (dup2 big32 99)))
       (catch-err (lambda () (fcntl big32 F_GETFL)))
       (catch-err (lambda () (fcntl 0 (+ F_GETFL big32))))
       (catch-err (lambda () (fsync big32)))))
(newline)

;; 2. process / signals / userdb / select truncation
(write
 (list 'proc-int-trunc
       (catch-err (lambda () (waitpid big32 WNOHANG)))
       (catch-err (lambda () (waitpid -1 (+ WNOHANG big32))))
       (catch-err (lambda () (status:exit-val big32)))
       (catch-err (lambda () (status:term-sig big32)))
       (catch-err (lambda () (status:stop-sig big32)))
       (catch-err (lambda () (kill (+ (getpid) big32) 0)))
       (catch-err (lambda () (kill (getpid) big32)))
       (catch-err (lambda () (getpw big32)))
       (catch-err (lambda () (getgr big32)))
       (catch-err (lambda () (sleep big32)))
       (catch-err (lambda () (usleep big32)))
       (catch-err (lambda () (alarm big32)))
       (catch-err (lambda () (raise big32)))
       (catch-err (lambda () (sigaction (+ SIGUSR1 big32))))
       (catch-err (lambda () (select (list big32) '() '() 0)))))
(newline)
