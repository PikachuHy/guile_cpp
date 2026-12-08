;; Review R80: src/misc.cpp
;; 1. Worker thread uncaught throw in call-with-new-thread must NOT leak worker's
;;    pending_throw_frames into parent thread's subsequent (make-stack #t)!
;; 2. (async non-proc) must raise wrong-type-arg.
;; 3. (system-async-mark non-proc bad-thread) must validate arg 1 before arg 2.

(define (err-info thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k . a)
      (list 'err k (if (and (pair? a) (pair? (cdr a)) (pair? (cddr a)) (pair? (caddr a)))
                       (car (caddr a))
                       #f)))))

(define (stack-has-proc? proc)
  (let* ((st (make-stack #t))
         (n (if (stack? st) (stack-length st) 0)))
    (let loop ((i 0))
      (cond ((>= i n) #f)
            ((eq? (frame-procedure (stack-ref st i)) proc) #t)
            (else (loop (+ i 1)))))))

;; 1. Worker thread throws an uncaught exception (handled by thread handler, or reported to string port)
(define (worker-boom-r80) (throw 'worker-err))
(let* ((err-out (open-output-string))
       (t1 (with-error-to-port err-out
             (lambda () (call-with-new-thread worker-boom-r80))))
       (leaked1 (stack-has-proc? worker-boom-r80))
       (t2 (call-with-new-thread worker-boom-r80 (lambda (k . a) (list 'handled k))))
       (leaked2 (stack-has-proc? worker-boom-r80)))
  (write (list 'thread-throw-isolation
               (thread-exited? t1) leaked1
               (join-thread t2) leaked2))
  (newline))

;; 2. async & system-async-mark parameter validation
(let ((a1 (err-info (lambda () (async 42))))
      (a2 (err-info (lambda () (system-async-mark 42 'not-a-thread))))
      (a3 (err-info (lambda () (system-async-mark (lambda () #f) 'not-a-thread)))))
  (write (list 'async-contracts a1 a2 a3))
  (newline))
