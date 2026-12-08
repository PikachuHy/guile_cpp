;; Reproduces crash/OOM/hang bugs:
;; 1. make-array / make-typed-array signed int64 overflow -> 0-len backing vec -> array-ref SIGSEGV (src/arrays.cpp:588-640)
;; 2. make-subclass-object SIGSEGV on non-vtable struct (src/struct.cpp:459-471)
;; 3. tm:sec / set-tm:sec! unchecked VectorObj cast & OOB (src/stime.cpp:211-220)
;; 4. transpose-array huge axis index 24TB allocation OOM/hang (src/arrays.cpp:978-990)
;; 5. SRFI-60 list->integer infinite OOM hang on circular list (src/srfi1_60.cpp:117-127)
;; 6. eval / primitive-eval infinite recursion / stack overflow on cyclic list (src/eval.cpp:312-348)

(use-modules (srfi srfi-60))

(define (catch-err thunk)
  (catch #t (lambda () (thunk) 'no-err) (lambda (k . a) k)))

;; 1. make-array signed int64 overflow
(define array-ovf-err
  (catch-err
   (lambda ()
     (let ((a (make-array 42 (list (- (expt 2 62)) (expt 2 62)))))
       (array-ref a 0)))))

;; 2. make-subclass-object on non-vtable struct
(define subclass-non-vtable-err
  (catch-err
   (lambda ()
     (make-subclass-object (make-struct (make-vtable "") 0) "pw"))))

;; 3. tm:sec / tm:zone / set-tm:zone! on non-vector and short vector
(define tm-bad-type-err (catch-err (lambda () (tm:sec 42))))
(define tm-short-vec-err (catch-err (lambda () (tm:zone #(1 2 3)))))
(define tm-set-bad-err (catch-err (lambda () (set-tm:zone! #(1 2 3) "UTC"))))

;; 4. transpose-array huge axis index
(define transpose-huge-axis-err
  (catch-err (lambda () (transpose-array #(1 2 3) 1000000000000))))

;; 5. SRFI-60 list->integer circular list
(define list->int-cycle-err
  (catch-err
   (lambda ()
     (let ((c (list #t #f)))
       (set-cdr! (cdr c) c)
       (list->integer c)))))

;; 6. eval / primitive-eval on cyclic quoted list
(define eval-cycle-err
  (catch-err
   (lambda ()
     (let ((c (list 1)))
       (set-cdr! c c)
       (eval (list 'quote c) (interaction-environment))))))

(write (list (not (eq? array-ovf-err 'no-err))
             (eq? subclass-non-vtable-err 'wrong-type-arg)
             (eq? tm-bad-type-err 'wrong-type-arg)
             (not (eq? tm-short-vec-err 'no-err))
             (not (eq? tm-set-bad-err 'no-err))
             (not (eq? transpose-huge-axis-err 'no-err))
             (eq? list->int-cycle-err 'wrong-type-arg)
             (eq? eval-cycle-err 'syntax-error)))
(newline)
