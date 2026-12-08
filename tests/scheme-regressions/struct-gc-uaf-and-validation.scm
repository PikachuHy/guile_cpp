;; Review R63: src/struct.cpp GC rooting (UAF under moving GC) & arg validation order
;; 1. Arg-1 validation before arg-2 in struct-ref, struct-set!, make-struct,
;;    make-vtable-vtable, and make-class-object non-vtable subr name
;; 2. make-struct / make-vtable / make-vtable-vtable / make-class-object /
;;    make-subclass-object / set-struct-vtable-name! / struct_equal under GC

(define raw-op-class <operator-class>)

(use-modules (oop goops))

(define (err-info thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k subr . rest) (list 'err k subr))))

;; 1. Arg validation order & exact subr names
(let ((vt (make-vtable "pw")))
  (let ((s (make-struct vt 0 'hello)))
    (write (list
      (err-info (lambda () (struct-ref "bad" -1)))
      (err-info (lambda () (struct-ref "bad" "bad2")))
      (err-info (lambda () (struct-set! "bad" -1 'x)))
      (err-info (lambda () (struct-set! "bad" "bad2" 'x)))
      (err-info (lambda () (make-struct "bad" -1)))
      (err-info (lambda () (make-vtable-vtable 42 -1)))
      (err-info (lambda () (make-class-object s "pw")))))
    (newline)))

;; 2. GC rooting across struct / vtable / subclass / vtable-name / struct_equal
(define-class <eq-box> ()
  (x #:init-keyword #:x #:accessor eqb-x))

(define (churn)
  (let loop ((i 0) (acc '()))
    (if (= i 150) (gc) (loop (+ i 1) (cons (make-string 24 #\a) acc)))))

(define-method (equal? (a <eq-box>) (b <eq-box>))
  (churn)
  (= (eqb-x a) (eqb-x b)))

(let* ((op-cls (make-class-object raw-op-class "pw"))
       (sub-cls (make-subclass-object op-cls "pw"))
       (vtvt (make-vtable-vtable "pw" 0 #f 'meta-val))
       (vt (make-vtable "pwpw"))
       (vt-tail (make-vtable "pwuW"))
       (s1 (make-struct vt 0 (make <eq-box> #:x 1) (make <eq-box> #:x 2)))
       (s2 (make-struct vt 0 (make <eq-box> #:x 1) (make <eq-box> #:x 2)))
       (s3 (make-struct vt 0 (make <eq-box> #:x 1) (make <eq-box> #:x 9)))
       (st (make-struct vt-tail 2 'head 10 20)))
  (set-struct-vtable-name! vt 'my-test-vtable)
  (write (list
    (struct-vtable? op-cls)
    (struct-vtable? sub-cls)
    (struct-vtable? vtvt)
    (struct-vtable-name vt)
    (equal? s1 s2)
    (equal? s1 s3)
    (struct-ref st 0)
    (struct-ref st 1)
    (struct-ref st 2)
    (struct-ref st 3)))
  (newline))
