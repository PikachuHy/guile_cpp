;; Review Round 16: src/error.cpp, src/fluids.cpp, and with-fluid*/with-fluids*/with-dynamic-state contracts

(define (capture-throw-handler f thunk)
  (let ((seen #f))
    (catch #t
      (lambda ()
        (with-throw-handler #t
          thunk
          (lambda (k . a)
            (set! seen (list k (if (pair? a) (car a) #f) (fluid-ref f))))))
      (lambda (k . a) #f))
    seen))

;; 1. with-fluid*, with-fluids*, with-dynamic-state must validate thunk as procedure BEFORE mutating state
(let* ((f (make-fluid 'outer))
       (ds (make-dynamic-state)))
  (with-dynamic-state ds (lambda () (fluid-set! f 'in-ds)))
  (write (list 'fluid-thunk-validation
               (capture-throw-handler f (lambda () (with-fluid* f 'inner 123)))
               (capture-throw-handler f (lambda () (with-fluids* (list f) (list 'inner2) 123)))
               (capture-throw-handler f (lambda () (with-fluids* '() '() 123)))
               (capture-throw-handler f (lambda () (with-dynamic-state ds 123)))
               (fluid-ref f))))
(newline)

;; 2. make-dynamic-state write barrier & GC pressure with young-gen fluid values
(let ((f (make-fluid 'init)))
  (fluid-set! f (list 'a 'b 'c))
  (let* ((ds1 (make-dynamic-state))
         (ds2 (make-dynamic-state ds1)))
    (fluid-set! f 'changed)
    (gc)
    (write (list 'dynamic-state-gc
                 (fluid-ref f)
                 (with-dynamic-state ds1 (lambda () (fluid-ref f)))
                 (with-dynamic-state ds2 (lambda () (fluid-ref f)))))))
(newline)

;; 3. Error construction under GC pressure (wrong-type-arg, out-of-range, syserror, scm-error)
(let ((bad (list 'bad 'obj)))
  (write (list 'error-gc
               (catch #t (lambda () (car bad) (car 42)) (lambda (k subr . r) (list k subr)))
               (catch #t (lambda () (vector-ref #(1 2) 9)) (lambda (k subr . r) (list k subr)))
               (catch #t (lambda () (open-input-file "/nonexistent-r16-path-xyz"))
                      (lambda args (list (car args) (integer? (system-error-errno args)))))
               (catch 'custom-r16 (lambda () (scm-error 'custom-r16 "r16" "~A" (list bad) #f))
                      (lambda (k subr msg margs data) (list k subr (equal? margs (list bad))))))))
(newline)
