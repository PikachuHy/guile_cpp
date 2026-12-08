;; Review R72: src/eval.cpp display-backtrace / display-application / make-stack
;; validation, integer truncation, negative first OOB crash, and GC rooting

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

(define (f3) (make-stack #t))
(define (f2) (car (list (f3))))
(define (f1) (car (list (f2))))

(let* ((stk (f1))
       (out (open-output-string))
       (closed-out (open-output-string)))
  (close-output-port closed-out)
  ;; 1. Invalid port / non-stack / negative first / huge first in display-backtrace
  (let ((r1 (err-key (lambda () (display-backtrace stk 42))))
        (r2 (err-key (lambda () (display-backtrace stk (open-input-string "x")))))
        (r3 (err-key (lambda () (display-backtrace stk closed-out))))
        (r4 (err-key (lambda () (display-backtrace stk out -1))))
        (r5 (err-key (lambda () (display-backtrace 'not-a-stack out))))
        (r6 (err-key (lambda () (display-backtrace stk out 0 -5)))))
    ;; Huge first (> length, and multiple of 2^32) must NOT wrap to 0 and print frames!
    (let ((out-huge (open-output-string)))
      (display-backtrace stk out-huge (expt 2 32))
      (let ((huge-str (get-output-string out-huge)))
        (write (list 'backtrace-validation r1 r2 r3 r4 r5 r6 (equal? huge-str "Backtrace:\n")))
        (newline))))

  ;; 2. display-application port validation
  (let ((da1 (err-key (lambda () (display-application '(foo 1) 42))))
        (da2 (err-key (lambda () (display-application '(foo 1) (open-input-string "x")))))
        (da3 (err-key (lambda () (display-application '(foo 1) closed-out)))))
    (write (list 'display-app-validation da1 da2 da3))
    (newline))

  ;; 3. make-stack narrowing & continuation stack building under GC
  (let* ((sub (make-stack stk 1))
         (k-stk (call-with-current-continuation (lambda (k) (make-stack k 1)))))
    (write (list 'make-stack-gc
                 (stack? sub)
                 (= (stack-length sub) (- (stack-length stk) 1))
                 (stack? k-stk)
                 (> (stack-length k-stk) 0)))
    (newline)))
