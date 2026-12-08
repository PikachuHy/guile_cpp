(use-modules (ice-9 regex) (ice-9 threads) (srfi srfi-4))

(define (assert-eq name got expected)
  (if (not (equal? got expected))
      (begin
        (display "FAIL: ") (display name)
        (display " got=") (write got)
        (display " expected=") (write expected)
        (newline)
        (exit 1))))

(define (assert-err name expected-key thunk)
  (let ((res (catch #t
               (lambda () (cons 'ok (thunk)))
               (lambda (key . args) (cons 'err key)))))
    (if (not (and (eq? (car res) 'err)
                  (or (not expected-key) (eq? (cdr res) expected-key))))
        (begin
          (display "FAIL-ERR: ") (display name)
          (display " got=") (write res)
          (display " expected-key=") (write expected-key)
          (newline)
          (exit 1)))))

;; R181-R185: POSIX
;; 1. 2-arg fcntl (default arg3=0) works cleanly
(let ((p (pipe)))
  (let ((fl (fcntl (car p) F_GETFD)))
    (assert-eq "fcntl-2arg-getfd" (integer? fl) #t)
    (assert-eq "fcntl-2arg-setfd" (integer? (fcntl (car p) F_SETFD)) #t)
    (assert-eq "fcntl-2arg-setfd-zeroed" (fcntl (car p) F_GETFD) 0))
  (close-port (car p))
  (close-port (cdr p)))

;; 2. sigaction 4th thread argument delivers only on targeted thread
(let* ((main-t (current-thread))
       (ran-on #f)
       (old-h (sigaction SIGUSR1)))
  (sigaction SIGUSR1 (lambda (s) (set! ran-on (current-thread))) 0 main-t)
  (raise SIGUSR1)
  (sigaction SIGUSR1 (car old-h) (cdr old-h))
  (assert-eq "sigaction-target-thread" (eq? ran-on main-t) #t))

;; 3. select EINTR retry notices newly buffered input pushed by signal handler
(let* ((p (pipe))
       (rport (car p))
       (wport (cdr p))
       (old-h (sigaction SIGALRM)))
  (sigaction SIGALRM (lambda (s) (unread-char #\X rport)))
  (alarm 1)
  (let ((res (select (list rport) '() '() 5)))
    (alarm 0)
    (sigaction SIGALRM (car old-h) (cdr old-h))
    (assert-eq "select-eintr-buffered-ready" (length (car res)) 1)
    (assert-eq "select-eintr-buffered-char" (read-char rport) #\X))
  (close-port rport)
  (close-port wport))

;; R186-R190: Socket & Time
;; 4. shutdown flushes buffered output socket port before shutting down write side
(let* ((sp (socketpair PF_UNIX SOCK_STREAM 0))
       (a (car sp))
       (b (cdr sp))
       (buf (make-string 16 #\space)))
  (setvbuf a _IOFBF 1024)
  (display "hello" a)
  (shutdown a SHUT_WR)
  (let ((n (recv! b buf)))
    (assert-eq "shutdown-flushed-len" n 5)
    (assert-eq "shutdown-flushed-data" (substring buf 0 n) "hello"))
  (close-port a)
  (close-port b))

;; 5. strftime accepts tm_mday == 0 from strptime & honors tm:gmtoff for %z
(assert-eq "strftime-strptime-mday0"
           (strftime "%H:%M" (car (strptime "%H:%M" "14:30")))
           "14:30")
(assert-eq "strftime-%z-gmtime"
           (strftime "%z" (gmtime 0))
           "+0000")
(assert-eq "strftime-%z-est5"
           (strftime "%z" (localtime 86400 "EST+5"))
           "-0500")
(assert-eq "strftime-escaped-%%z"
           (strftime "%%z" (gmtime 0))
           "%z")

;; 6. strftime rejects extreme tm_year that would overflow %G/%Y
(assert-err "strftime-tm-year-min-overflow" 'out-of-range
            (lambda () (strftime "%G" #(0 0 0 1 0 -2147481748 0 0 0 0 "GMT"))))
(assert-err "strftime-tm-year-max-overflow" 'out-of-range
            (lambda () (strftime "%G" #(0 0 0 31 11 2147481747 0 0 0 0 "GMT"))))

;; 7. get-internal-real-time and get-internal-run-time return non-negative integers
(assert-eq "internal-real-time" (>= (get-internal-real-time) 0) #t)
(assert-eq "internal-run-time" (>= (get-internal-run-time) 0) #t)

;; R191-R195: Regex & Random
;; 8. Empty regexp "" works cleanly on macOS & list-matches "" "ab" matches 3 positions
(let ((ms (list-matches "" "ab")))
  (assert-eq "empty-regexp-count" (length ms) 3)
  (assert-eq "empty-regexp-starts" (map match:start ms) '(0 1 2))
  (assert-eq "empty-regexp-ends" (map match:end ms) '(0 1 2)))

;; 9. random:hollow-sphere! and random:solid-sphere! on vectors, f64/f32 uvecs, arrays, empty
(let ((st (seed->random-state 42))
      (v (make-vector 3 0.0))
      (f64 (f64vector 0.0 0.0 0.0))
      (f32 (f32vector 0.0 0.0 0.0))
      (v0 (make-vector 0)))
  (random:hollow-sphere! v st)
  (let ((n2 (+ (* (vector-ref v 0) (vector-ref v 0))
               (* (vector-ref v 1) (vector-ref v 1))
               (* (vector-ref v 2) (vector-ref v 2)))))
    (assert-eq "hollow-sphere-vec-norm" (< (abs (- n2 1.0)) 1e-9) #t))
  (random:solid-sphere! f64 st)
  (let ((n2 (+ (* (f64vector-ref f64 0) (f64vector-ref f64 0))
               (* (f64vector-ref f64 1) (f64vector-ref f64 1))
               (* (f64vector-ref f64 2) (f64vector-ref f64 2)))))
    (assert-eq "solid-sphere-f64-in-ball" (<= n2 (+ 1.0 1e-9)) #t))
  (random:hollow-sphere! f32 st)
  (let ((n2 (+ (* (f32vector-ref f32 0) (f32vector-ref f32 0))
               (* (f32vector-ref f32 1) (f32vector-ref f32 1))
               (* (f32vector-ref f32 2) (f32vector-ref f32 2)))))
    (assert-eq "hollow-sphere-f32-norm" (< (abs (- n2 1.0)) 1e-5) #t))
  (random:hollow-sphere! v0 st)
  (random:solid-sphere! v0 st)
  (assert-eq "sphere-empty-ok" (vector-length v0) 0))

;; 10. random:normal-vector! rejects empty non-float typed arrays
(assert-err "normal-vec-empty-u8-array" 'wrong-type-arg
            (lambda () (random:normal-vector! (make-typed-array 'u8 0 '(1 0)))))
(assert-err "hollow-sphere-empty-u8-array" 'wrong-type-arg
            (lambda () (random:hollow-sphere! (make-typed-array 'u8 0 '(1 0)))))

;; 11. datum->random-state rejects non-finite cached Box-Muller normal (NaN/Inf)
(let* ((rs (datum->random-state (list 1 2 3 4 #t (/ 0.0 0.0))))
       (x (random:normal rs)))
  (assert-eq "datum-nan-cache-rejected" (and (real? x) (= x x)) #t))

(display "PASS\n")
