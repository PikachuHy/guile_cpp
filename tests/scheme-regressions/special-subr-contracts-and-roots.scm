;; Review R78: src/bytecode/bc_vm_loop.cpp SpecialSubr argument validation & GC rooting
;; (local-eval env validation, catch/lazy-catch/with-throw-handler proc validation,
;;  call-with-blocked/unblocked-asyncs proc validation before unblocking,
;;  and reloading GC-rooted stk slots instead of stale C++ locals in skip_range!)

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

;; 1. local-eval 2nd argument must be a lexical environment (pair or '())
(let ((le1 (err-key (lambda () (local-eval '(+ 1 2) 42))))
      (le2 (err-key (lambda () (local-eval '(+ 1 2) "bad"))))
      (le3 (err-key (lambda () (local-eval '(+ 1 2) #f))))
      (le4 (local-eval '(+ 1 2))))
  (write (list 'local-eval-env le1 le2 le3 le4))
  (newline))

;; 2. catch / lazy-catch / with-throw-handler must validate thunk & handler upfront
(let ((c1 (err-key (lambda () (catch 'foo (lambda () 'ok) 42))))
      (c2 (err-key (lambda () (catch 'foo 42 (lambda (k . a) 'h)))))
      (c3 (err-key (lambda () (lazy-catch 'foo (lambda () 'ok) 42))))
      (c4 (err-key (lambda () (lazy-catch 'foo 42 (lambda (k . a) 'h)))))
      (c5 (err-key (lambda () (with-throw-handler 'foo (lambda () 'ok) 42))))
      (c6 (err-key (lambda () (with-throw-handler 'foo 42 (lambda (k . a) 'h))))))
  (write (list 'catch-validation c1 c2 c3 c4 c5 c6))
  (newline))

;; 3. call-with-blocked-asyncs / call-with-unblocked-asyncs validate proc BEFORE mutating block count
(let ((ba1 (err-key (lambda () (call-with-blocked-asyncs 42))))
      (ua1 (call-with-blocked-asyncs
             (lambda ()
               (err-key (lambda () (call-with-unblocked-asyncs 42)))))))
  (write (list 'async-proc-validation ba1 ua1))
  (newline))

;; 4. Young-gen compact closures passed to with-fluid* / with-fluids* / catch / call/cc
;;    under GC zeal (verifies stk[...] reload instead of stale skip_range locals!)
(let ((f1 (make-fluid 1))
      (f2 (make-fluid 2)))
  (define (make-adder n) (lambda () (+ n (fluid-ref f1) (fluid-ref f2))))
  (let ((r1 (with-fluid* f1 10 (make-adder 100)))
        (r2 (with-fluids* (list f1 f2) (list 10 20) (make-adder 200)))
        (r3 (catch 'boom (make-adder 300) (lambda (k . a) 'bad)))
        (r4 (call-with-current-continuation
              (let ((base 400))
                (lambda (k) (k (+ base 5)))))))
    (write (list 'special-subr-gc r1 r2 r3 r4))
    (newline)))
