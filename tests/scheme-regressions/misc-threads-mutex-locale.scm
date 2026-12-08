;; Review Round 17: src/misc.cpp call-with-new-thread unwind barrier, lock-mutex timeout, setlocale bounds, make-mutex flags

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) k)))

;; 1. Exception from dynamic-wind after-thunk during thread unwind must NOT escape call-with-new-thread
(let ((err-out
       (with-output-to-string
         (lambda ()
           (let ((old-err (current-error-port)))
             (set-current-error-port (current-output-port))
             (dynamic-wind
               (lambda () #f)
               (lambda ()
                 (let ((th (call-with-new-thread
                            (lambda ()
                              (dynamic-wind
                                (lambda () #f)
                                (lambda () (throw 'inner-err))
                                (lambda () (throw 'after-err)))))))
                   (write (list 'thread-after-no-escape
                                (thread? th)
                                (thread-exited? th)
                                (join-thread th)))
                   (newline)))
               (lambda ()
                 (set-current-error-port old-err))))))))
  (write (list 'thread-after-logged (string? err-out) (> (string-length err-out) 0))))
(newline)

;; 1b. Same when custom thread handler catches the replacement after-thunk exception
(let* ((seen #f)
       (th (call-with-new-thread
            (lambda ()
              (dynamic-wind
                (lambda () #f)
                (lambda () (throw 'inner-err))
                (lambda () (throw 'after-err))))
            (lambda (k . a)
              (set! seen k)
              (list 'handled k)))))
  (write (list 'thread-after-handler seen (join-thread th))))
(newline)

;; 2. lock-mutex optional timeout validation and timeout return (#f) when held by another thread
(let ((m (make-mutex)))
  (lock-mutex m)
  (let* ((other-timeout-int
          (join-thread (call-with-new-thread (lambda () (lock-mutex m 0)))))
         (other-timeout-pair
          (join-thread (call-with-new-thread (lambda () (lock-mutex m '(0 . 0))))))
         (same-thread-deadlock
          (err-key (lambda () (lock-mutex m 0))))
         (bad-timeout-type
          (err-key (lambda () (lock-mutex m "not-a-time")))))
    (unlock-mutex m)
    (let ((bad-timeout-unlocked (err-key (lambda () (lock-mutex m "not-a-time"))))
          (still-unlocked (not (mutex-locked? m))))
      (write (list 'lock-mutex-timeout
                   other-timeout-int
                   other-timeout-pair
                   same-thread-deadlock
                   bad-timeout-type
                   bad-timeout-unlocked
                   still-unlocked)))))
(newline)

;; 3. setlocale category int overflow must throw out-of-range, not truncate to LC_ALL
(write (list 'setlocale-bounds
             (string? (setlocale LC_ALL))
             (err-key (lambda () (setlocale (ash 1 40))))
             (err-key (lambda () (setlocale (- (ash 1 40)))))))
(newline)

;; 4. make-mutex rejects unknown flags
(write (list 'make-mutex-flags
             (mutex? (make-mutex))
             (mutex? (make-mutex 'recursive))
             (err-key (lambda () (make-mutex 'unknown-flag)))
             (err-key (lambda () (make-mutex 123)))))
(newline)
