;; Regression: make-dynamic-state copies current-dynamic-state and rejects #f,
;; with-fluids* checks list lengths, dynamic-wind validates procs upfront,
;; catch validates key/pre-unwind, run-asyncs returns #t & validates list, eval rejects bad env.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

(define fl (make-fluid))
(fluid-set! fl 'outer)
(define ds1 (make-dynamic-state))
(define r-ds
  (with-dynamic-state ds1
    (lambda ()
      (fluid-set! fl 'in-ds1)
      (let ((ds2 (make-dynamic-state)))
        (with-dynamic-state ds2 (lambda () (fluid-ref fl)))))))

(define r-ds-bad (err-key (lambda () (make-dynamic-state #f))))
(define r-wf (err-key (lambda () (with-fluids* (list (make-fluid) (make-fluid)) (list 1) (lambda () 'ok)))))
(define dw-ran #f)
(err-key (lambda () (dynamic-wind (lambda () (set! dw-ran #t)) (lambda () 1) 'bad)))
(define r-c1 (err-key (lambda () (catch 123 (lambda () 'ok) (lambda a a)))))
(define r-c2 (err-key (lambda () (catch 'a (lambda () (throw 'a)) (lambda a 'c) 123))))
(define r-ra1 (run-asyncs '()))
(define r-ra2 (err-key (lambda () (run-asyncs 42))))
(define r-ev (err-key (lambda () (eval '(+ 1 2) 42))))

(write (list r-ds r-ds-bad r-wf dw-ran r-c1 r-c2 r-ra1 r-ra2 r-ev))
(newline)
