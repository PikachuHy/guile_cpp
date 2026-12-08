;; Reproduces: `call-with-new-thread` `current-thread` identity & fluid isolation,
;;             `wait-condition-variable` mutex unlock during wait, `basename` edge cases,
;;             `gmtime` overflow error check, `search-path` non-existent absolute path,
;;             and `scm-error` key symbol validation
;;             (src/misc.cpp:258, 270; src/posix.cpp:464-479; src/stime.cpp:146;
;;              src/load.cpp:246; src/error.cpp:84)

(use-modules (ice-9 threads))

;; 1. Inside `call-with-new-thread`, `(current-thread)` must equal the new `<thread>`,
;;    and `fluid-set!` inside the child thread must not overwrite the parent's fluid!
(define test-fl (make-fluid))
(fluid-set! test-fl 'parent-val)
(define child-th
  (call-with-new-thread
   (lambda ()
     (let ((me (current-thread))
           (inherited (fluid-ref test-fl)))
       (fluid-set! test-fl 'child-val)
       (cons me (cons inherited (fluid-ref test-fl)))))))
(define child-res (join-thread child-th))
(define thread-id-ok (eq? child-th (car child-res)))
(define parent-fluid-intact (eq? (fluid-ref test-fl) 'parent-val))

;; 2. `wait-condition-variable` must unlock `mutex` while waiting so a signal handler
;;    delivered during the wait can acquire `mutex` without deadlocking/throwing!
(define cv (make-condition-variable))
(define mtx (make-mutex))
(define async-acquired-mtx #f)
(sigaction SIGALRM
  (lambda (sig)
    (if (try-mutex mtx)
        (begin
          (set! async-acquired-mtx #t)
          (signal-condition-variable cv)
          (unlock-mutex mtx)))))
(lock-mutex mtx)
(alarm 1)
(wait-condition-variable cv mtx (+ (current-time) 3))
(alarm 0)
(define mtx-relocked (mutex-locked? mtx))
(unlock-mutex mtx)

;; 3. POSIX `basename`, `gmtime` overflow, `search-path` absolute path, and `scm-error` key validation
(define base-empty (basename ""))
(define base-same-suf (basename "foo" "foo"))
(define gmtime-ovf
  (catch #t (lambda () (gmtime (- (ash 1 63) 1)) 'no-err) (lambda (k . a) k)))
(define search-abs-missing
  (let ((name "/definitely/does/not/exist/guile_cpp_nonexistent"))
    (equal? name (search-path '(".") name))))
(define scm-err-key-type
  (catch #t (lambda () (scm-error 123 #f "msg" '() #f)) (lambda (k . a) k)))

(write (list thread-id-ok
             parent-fluid-intact
             async-acquired-mtx
             mtx-relocked
             base-empty
             base-same-suf
             gmtime-ovf
             search-abs-missing
             scm-err-key-type))
(newline)
