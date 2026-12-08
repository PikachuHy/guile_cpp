;; Review R64: src/goops.cpp slot access contracts & GC rooting
;; 1. slot-exists-using-class? must inspect the `cls` argument, NOT (class-of obj)
;; 2. slot-ref, slot-set!, and slot-bound? must validate slot-name is a symbol
;; 3. slot-ref / slot-set! must root obj/cls/slot-name/value across custom getter /
;;    change-class / slot-unbound callbacks under moving GC

(use-modules (oop goops))

(define (err-info thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k subr . rest) (list 'err k subr))))

(define-class <base-r64> ()
  (a #:init-value 1))

(define-class <sub-r64> (<base-r64>)
  (b #:init-value 2))

(define-class <other-r64> ()
  (only-other #:init-value 3))

(define bobj (make <base-r64>))
(define sobj (make <sub-r64>))

;; 1. slot-exists-using-class? must use the supplied class argument
(write (list
  (slot-exists-using-class? <base-r64> sobj 'a)
  (slot-exists-using-class? <base-r64> sobj 'b)
  (slot-exists-using-class? <sub-r64> sobj 'b)
  (slot-exists-using-class? <other-r64> bobj 'only-other)
  (slot-exists-using-class? <other-r64> bobj 'a)))
(newline)

;; 2. slot-ref / slot-set! / slot-bound? validate slot-name is a symbol
(write (list
  (err-info (lambda () (slot-ref bobj 123)))
  (err-info (lambda () (slot-set! bobj 123 99)))
  (err-info (lambda () (slot-bound? bobj 123)))
  (err-info (lambda () (slot-exists? bobj 123)))))
(newline)

;; 3. slot-ref / slot-set! with custom allocating virtual getter & slot-unbound under GC
(define (churn)
  (let loop ((i 0) (acc '()))
    (if (= i 150) (gc) (loop (+ i 1) (cons (make-string 24 #\g) acc)))))

(define-class <virt-r64> ()
  (v #:allocation #:virtual
     #:slot-ref (lambda (o) (churn) ((@@ (oop goops) make-unbound)))
     #:slot-set! (lambda (o val) (churn) val)))

(define-method (slot-unbound (c <class>) (o <virt-r64>) name)
  (list 'caught-unbound (class-name c) name))

(let ((vo (make <virt-r64>)))
  (write (list
    (slot-ref vo 'v)
    (begin (slot-set! vo 'v (string-copy "fresh-val")) 'set-ok)))
  (newline))
