;; Review R73: src/eval.cpp lookup_binding malformed-env SIGSEGV & cycle hang,
;; procedure-environment inline-upval GC UAF, VM::apply continuation/rest-subr rooting,
;; and setter compact-struct guard

(use-modules (srfi srfi-9))

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

;; 1. Malformed lexical env frames in defined? / local-eval must NOT SIGSEGV!
(let ((r1 (err-key (lambda () (defined? 'x '(((x) . ()))))))
      (r2 (err-key (lambda () (defined? 'y '(((x y) . (1)))))))
      (r3 (err-key (lambda () (defined? 'y '(((x . y) . (1)))))))
      (r4 (err-key (lambda () (local-eval 'x '(((x) . ()))))))
      (r5 (err-key (lambda () (local-eval 'y '(((x y) . (1))))))))
  (write (list 'malformed-env r1 r2 r3 r4 r5))
  (newline))

;; 2. Cyclic lexical env & cyclic vars list must NOT infinite-loop!
(let ((cyc-env (list '((a) 1)))
      (cyc-vars (list 'a 'b)))
  (set-cdr! cyc-env cyc-env)
  (set-cdr! (cdr cyc-vars) cyc-vars)
  (let ((c1 (defined? 'missing cyc-env))
        (c2 (defined? 'missing (list (cons cyc-vars '(1 2 3))))))
    (write (list 'cyclic-env c1 c2))
    (newline)))

;; 3. procedure-environment on compact closure with inline upvals under GC zeal
;;    (inline_upvals_ptr() moves when young-gen CompactClosure is evacuated!)
(define (make-compact-upval-clo a b c)
  (lambda (x) (+ a b c x)))

(let* ((clo (make-compact-upval-clo 10 20 30))
       (env (procedure-environment clo))
       (v1 (local-eval '(list a b c) env)))
  (local-eval '(set! a 100) env)
  (write (list 'compact-proc-env v1 (clo 5)))
  (newline))

;; 4. Compact struct in setter & procedure?, plus young-gen multi-value continuation
(define-record-type <r73-rec> (make-r73-rec x y) r73-rec? (x r73-x) (y r73-y))
(let ((rec (make-r73-rec 1 2))
      (mv (call-with-values
            (lambda () (call-with-current-continuation (lambda (k) (k 7 8 9))))
            (lambda (a b c) (+ a b c)))))
  (write (list 'rec-and-cont (procedure? rec) (err-key (lambda () (setter rec))) mv))
  (newline))
