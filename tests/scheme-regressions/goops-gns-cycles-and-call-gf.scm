;; Review R70: src/goops.cpp slot_definition_using_name & test_slot_existence
;; non-pair crash & cycle infinite-loop, plus goops_call_gf* / goops_make /
;; goops_generic_has_methods GC rooting

(use-modules (oop goops))

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

;; 1. Non-pair entry & cyclic list in getters-n-setters must NOT SIGSEGV or hang!
(define-class <gns-r70> ()
  (a #:init-value 10))

(let* ((obj (make <gns-r70>))
       (orig-gns (slot-ref <gns-r70> 'getters-n-setters)))
  ;; Non-pair element in getters-n-setters -> previously SIGSEGV in car(car(slots))!
  (slot-set! <gns-r70> 'getters-n-setters (cons 'not-a-pair orig-gns))
  (let ((r1 (slot-exists? obj 'a))
        (r2 (slot-exists? obj 'missing))
        (r3 (slot-ref obj 'a))
        (r4 (err-key (lambda () (slot-ref obj 'missing)))))
    ;; Cyclic getters-n-setters -> previously infinite loop on missing slot!
    (let ((cyc (list (car orig-gns))))
      (set-cdr! cyc cyc)
      (slot-set! <gns-r70> 'getters-n-setters cyc)
      (let ((r5 (slot-exists? obj 'a))
            (r6 (slot-exists? obj 'missing))
            (r7 (slot-ref obj 'a))
            (r8 (err-key (lambda () (slot-ref obj 'missing)))))
        (slot-set! <gns-r70> 'getters-n-setters orig-gns)
        (write (list 'gns-safety r1 r2 r3 r4 r5 r6 r7 r8))
        (newline)))))

;; 2. goops_call_gf* (slot-missing / slot-unbound / change-class) & extended generic check under GC
(define-class <cb-r70> ()
  (x #:init-keyword #:x))

(define-method (slot-missing (c <class>) (o <cb-r70>) name)
  (list 'missing name))

(define-method (slot-unbound (c <class>) (o <cb-r70>) name)
  (list 'unbound name))

(let ((o (make <cb-r70>)))
  (write (list 'gf-hooks
               (slot-ref o 'x)
               (slot-ref o 'no-such-slot)))
  (newline))
