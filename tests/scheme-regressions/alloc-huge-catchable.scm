;; Huge allocation requests must raise a catchable Scheme error instead of
;; aborting on an uncaught std::bad_alloc. GNU 1.8.8 also aborts here
;; ("FATAL: memory error in realloc"); the expected file is the target.
(define (try thunk) (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) 'caught)))
(write (list (try (lambda () (make-vector (expt 2 46))))
             (try (lambda () (make-string (expt 2 46))))
             (try (lambda () (make-vector (expt 2 60) 0)))
             (try (lambda () (make-u8vector (expt 2 46))))))
(newline)
