;; R44: socket.cpp GC rooting/write-barriers & fill_sockaddr/sendto extra-arg validation

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f))
    (lambda (key . args)
      (list 'err key (and (pair? args) (car args))))))

;; 1. Extra trailing arguments in make-socket-address & sendto must be rejected
(write
 (list 'extra-args
       (catch-err (lambda () (make-socket-address AF_INET INADDR_LOOPBACK 80 'extra)))
       (catch-err (lambda () (make-socket-address AF_INET6 1 80 0 0 'extra)))
       (catch-err (lambda () (make-socket-address AF_UNIX "/tmp/sock-r44" 'extra)))
       (let* ((pair (socketpair AF_UNIX SOCK_DGRAM 0))
              (s1 (car pair))
              (s2 (cdr pair))
              (sa (make-socket-address AF_UNIX "/tmp/sock-r44-unused"))
              (r (catch-err (lambda () (sendto s1 "hi" sa 0 'extra)))))
         (close-port s1)
         (close-port s2)
         r)))
(newline)

;; 2. GC safety under allocation pressure for sockaddr_to_scm (AF_INET6 / AF_UNIX),
;;    socketpair, accept, and recvfrom!
(let ((v6-addr (inet-pton AF_INET6 "2001:db8::1234:5678")))
  (let loop ((i 0) (ok #t))
    (if (= i 30)
        (begin (write (list 'gc-sockaddr ok)) (newline))
        (let* ((sa6 (make-socket-address AF_INET6 v6-addr 8080 1 2))
               (sau (make-socket-address AF_UNIX "/tmp/r44-unix-path"))
               (pr (socketpair AF_UNIX SOCK_DGRAM 0))
               (s1 (car pr))
               (s2 (cdr pr)))
          (send s1 "ping")
          (let* ((buf (make-string 8 #\space))
                 (rf (recvfrom! s2 buf 0 0 4))
                 (step-ok (and (= (sockaddr:fam sa6) AF_INET6)
                               (= (sockaddr:addr sa6) v6-addr)
                               (= (sockaddr:port sa6) 8080)
                               (equal? (sockaddr:path sau) "/tmp/r44-unix-path")
                               (not (port-closed? s1))
                               (not (port-closed? s2))
                               (= (car rf) 4)
                               (equal? (substring buf 0 4) "ping")
                               (vector? (cdr rf)))))
            (close-port s1)
            (close-port s2)
            (loop (+ i 1) (and ok step-ok)))))))
