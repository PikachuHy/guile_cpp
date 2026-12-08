;; Campaign 2 Audit (K1-K7): GC Non-Greedy Guardian Cycles, GOOPS Class Redef & Custom Generic, after-gc-hook Re-entrancy

(use-modules (oop goops))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k . args) (list 'err k))))

;; K1: Non-greedy guardian reference cycle (A <-> B) must NOT UAF on subsequent GCs
(define k1-res
  (let ((g (make-guardian #f)))
    (define (scrub n) (if (> n 0) (begin (+ n 1) (scrub (- n 1)))))
    (define (add-cycle)
      (let ((a (vector #f 'tag-a))
            (b (vector #f 'tag-b)))
        (vector-set! a 0 b)
        (vector-set! b 0 a)
        (g a)
        (g b)
        #t))
    (add-cycle)
    (scrub 300)
    (gc)
    (scrub 300)
    (gc)
    ;; Drain all zombies across a couple of GC rounds (works identically under Release & ASan conservative stack scan)
    (let loop ((rounds 0) (tags '()))
      (if (>= rounds 6)
          (and (>= (length tags) 1)
               (let check ((xs tags))
                 (or (null? xs)
                     (and (or (eq? (car xs) 'tag-a) (eq? (car xs) 'tag-b))
                          (check (cdr xs))))))
          (let ((z (g)))
            (if z
                (loop rounds (cons (vector-ref z 1) tags))
                (begin (scrub 300) (gc) (loop (+ rounds 1) tags))))))))

;; K2: GOOPS %modify-class invalidates generic mcache and monomorphic gf_cache
(define-class <k2-parent> () (p #:init-value 10))
(define-class <k2-child> (<k2-parent>))
(define-generic k2-g)
(define-method (k2-g (x <k2-parent>)) 'from-parent)
(define k2-before (k2-g (make <k2-child>)))
(define-class <k2-child> ())
(define k2-after-mono (catch-key (lambda () (k2-g (make <k2-child>)))))
(define k2-parent-ok (k2-g (make <k2-parent>)))
(define k2-after-mcache (catch-key (lambda () (k2-g (make <k2-child>)))))
(define k2-res (list k2-before (car k2-after-mono) k2-parent-ok (car k2-after-mcache)))

;; K3: User subclass of <generic> can have methods added and be applied via apply-generic MOP
(define-class <k3-gen> (<generic>))
(define k3-g (make <k3-gen>))
(define-method (k3-g (x <integer>)) (* x 2))
(define-method (k3-g (x <string>)) (string-append "hi:" x))
(define k3-res (list (procedure? k3-g) (k3-g 21) (k3-g "goops")))

;; K4: Uninitialized class SI_CPL must not throw internal memq wrong-type-arg
(define k4-res
  (let ((c ((@@ (oop goops) %allocate-instance) <class> '())))
    (slot-set! c 'nfields 0)
    (let ((r (catch-key (lambda () ((@@ (oop goops) %prep-layout!) c)))))
      (not (and (eq? (car r) 'err) (eq? (cadr r) 'wrong-type-arg))))))

;; K5: after-gc-hook re-entrancy guard prevents infinite recursion when hook calls (gc)
(define k5-res
  (let ((n 0)
        (h #f))
    (set! h (lambda ()
              (set! n (+ n 1))
              (if (< n 20) (gc))))
    (add-hook! after-gc-hook h)
    (gc)
    (remove-hook! after-gc-hook h)
    n))

(write (list k1-res k2-res k3-res k4-res k5-res))
(newline)
