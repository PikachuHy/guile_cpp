;; R43: socket.cpp 32-bit int/uint32 truncation, embedded NUL guards, recvfrom! split bounds

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f #f))
    (lambda (key . args)
      (list 'err key
            (and (pair? args) (car args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (pair? (cdddr args)) (cadddr args))))))

;; 1. 32-bit truncation in inet-pton/inet-ntop/make-socket-address/socket/socketpair/getproto/gethost/getsockname/setsockopt/getsockopt/shutdown
(write
 (list 'int-trunc
       (let ((r (catch-err (lambda () (inet-pton (+ AF_INET (expt 2 32)) "127.0.0.1")))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (inet-ntop (+ AF_INET (expt 2 32)) INADDR_LOOPBACK)))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (make-socket-address (+ AF_INET (expt 2 32)) INADDR_LOOPBACK 80)))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (make-socket-address AF_INET6 1 80 (expt 2 32))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (make-socket-address AF_INET6 1 80 0 (expt 2 32))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (socket (+ AF_UNIX (expt 2 32)) SOCK_STREAM 0)))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (socketpair AF_UNIX (+ SOCK_STREAM (expt 2 32)) 0)))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (getproto (+ 6 (expt 2 32)))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (gethost (+ INADDR_LOOPBACK (expt 2 32)))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (getsockname (expt 2 32))))))
         (list (car r) (cadr r) (caddr r)))))
(newline)

;; 2. Embedded NUL checks in inet-aton, inet-pton, AF_UNIX make-socket-address, getproto, gethost
(write
 (list 'nul-guards
       (let ((r (catch-err (lambda () (inet-aton (string-append "127.0.0.1" (string #\nul) "junk"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (inet-pton AF_INET (string-append "127.0.0.1" (string #\nul) "junk"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (make-socket-address AF_UNIX (string-append "/tmp/a" (string #\nul) "b"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (getproto (string-append "tcp" (string #\nul) "junk"))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (gethost (string-append "localhost" (string #\nul) "junk"))))))
         (list (car r) (cadr r) (caddr r)))))
(newline)

;; 3. recvfrom! split start/end irritants and flags 32-bit truncation; send/recv!/setsockopt/getsockopt/shutdown flags truncation
(let* ((pair (socketpair AF_UNIX SOCK_DGRAM 0))
       (s1 (car pair))
       (s2 (cdr pair))
       (buf (make-string 4 #\x)))
  (write
   (list 'socket-ops
         ;; recvfrom! bad end must blame end (99), not start (1)
         (let ((r (catch-err (lambda () (recvfrom! s1 buf 0 1 99)))))
           (list (car r) (cadr r) (caddr r) (cadddr r)))
         ;; recvfrom! bad start must blame start (-1)
         (let ((r (catch-err (lambda () (recvfrom! s1 buf 0 -1 2)))))
           (list (car r) (cadr r) (caddr r) (cadddr r)))
         ;; recvfrom! 32-bit flags overflow
         (let ((r (catch-err (lambda () (recvfrom! s1 buf (expt 2 32) 0 4)))))
           (list (car r) (cadr r) (caddr r)))
         ;; send / recv! 32-bit flags overflow
         (let ((r (catch-err (lambda () (send s1 "hi" (expt 2 32))))))
           (list (car r) (cadr r) (caddr r)))
         (let ((r (catch-err (lambda () (recv! s1 buf (expt 2 32))))))
           (list (car r) (cadr r) (caddr r)))
         ;; setsockopt / getsockopt / shutdown 32-bit overflow
         (let ((r (catch-err (lambda () (setsockopt s1 (+ SOL_SOCKET (expt 2 32)) SO_REUSEADDR 1)))))
           (list (car r) (cadr r) (caddr r)))
         (let ((r (catch-err (lambda () (getsockopt s1 SOL_SOCKET (+ SO_TYPE (expt 2 32)))))))
           (list (car r) (cadr r) (caddr r)))
         (let ((r (catch-err (lambda () (shutdown s1 (+ SHUT_RD (expt 2 32)))))))
           (list (car r) (cadr r) (caddr r)))))
  (newline)
  (close-port s1)
  (close-port s2))
