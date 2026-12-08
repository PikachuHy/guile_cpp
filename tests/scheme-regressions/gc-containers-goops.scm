;; Audit Rounds 51-58: Permanent regressions for GC, Containers, Arrays, Sort, SRFI-1, Struct & GOOPS (E1-E13)

(use-modules (oop goops) (srfi srfi-1) (srfi srfi-4))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; E1: CompactStruct vs FullView — set-object-procedure! & %set-object-setter! must never OOB-write CompactStruct,
;; and make-struct on a GOOPS class must allocate a full StructObj (never CompactStruct).
(define-class <e1-box> () (val #:init-value 7))
(let* ((vt (make-vtable-vtable "pr" 0))
       (st (make-struct vt 0 'a))
       (r1 (err-key (lambda () (set-object-procedure! st (lambda () 1)))))
       (r2 (err-key (lambda () ((@@ (oop goops) %set-object-setter!) st (lambda () 2)))))
       (inst (make-struct <e1-box> 0 42)))
  (write (list 'e1 r1 r2 (instance? inst) (struct-ref inst 0)))
  (newline))

;; E2: %prep-layout! must validate_class (not validate_instance -> OOB slots[21] read!)
(define-class <e2-small> () (x #:init-value 1))
(let* ((inst (make <e2-small>))
       (r (err-key (lambda () ((@@ (oop goops) %prep-layout!) inst)))))
  (write (list 'e2 r))
  (newline))

;; E3: hash-ref / hash-set! / hash-remove! with f64vector & nested array keys must NOT abort in NoGcScope!
(let ((ht (make-hash-table 7))
      (k1 (f64vector 1.5 2.5))
      (k2 (list (f64vector 3.5 4.5))))
  (hash-set! ht k1 'found-f64)
  (hash-set! ht k2 'found-nested)
  (let* ((v1 (hash-ref ht (f64vector 1.5 2.5)))
         (v2 (hash-ref ht (list (f64vector 3.5 4.5))))
         (rm (hash-remove! ht (f64vector 1.5 2.5)))
         (after (hash-ref ht (f64vector 1.5 2.5) 'gone)))
    (write (list 'e3 v1 v2 (pair? rm) after))
    (newline)))

;; E4: goops_resolve_generic with GC during generic resolution
(define-generic e4-gf)
(define-class <e4-a> () (x #:init-value 10))
(define-method (e4-gf (o <e4-a>))
  (gc)
  (+ (slot-ref o 'x) 1))
(let ((res (e4-gf (make <e4-a>))))
  (write (list 'e4 res))
  (newline))

;; E5: GC tracing of StructObj when %prep-layout! shrinks layout shorter than existing instance's slots
(define-class <e5-shrunk> ()
  (a #:init-value 'ok)
  (b #:class <foreign-slot> #:init-value 0))
(let* ((obj (make <e5-shrunk>)))
  (struct-set! obj 1 #xdeadbeef12345678)
  (let ((orig-slots (slot-ref <e5-shrunk> 'slots))
        (orig-gns (slot-ref <e5-shrunk> 'getters-n-setters)))
    (slot-set! <e5-shrunk> 'slots (list (car orig-slots)))
    (slot-set! <e5-shrunk> 'getters-n-setters (list (car orig-gns)))
    (slot-set! <e5-shrunk> 'nfields 1)
    ((@@ (oop goops) %prep-layout!) <e5-shrunk>)
    (gc)
    (write (list 'e5 (eq? (struct-ref obj 0) 'ok)))
    (newline)))

;; E6: rehash_table must not hang on a cyclic bucket chain
(let ((ht (make-hash-table 3)))
  (hash-set! ht 'a 1)
  (hash-set! ht 'b 2)
  (let ((c (cons (cons 'c 3) '())))
    (set-cdr! c c)
    (let ((b (hash-create-handle! ht 'd 4)))
      (hash-set! ht 'e 5)
      (hash-set! ht 'f 6)
      (write (list 'e6 (hash-ref ht 'a) (hash-ref ht 'f) (pair? b)))
      (newline))))

;; E7 & E10: make-shared-array GC during mapfunc + array-equal? with f64vectors + cyclic %array-prepare-iter
(let* ((base (f64vector 1.0 2.0 3.0 4.0))
       (sh (make-shared-array base
                              (lambda (i) (gc) (list i))
                              '(0 3)))
       (eq1 (array-equal? sh (f64vector 1.0 2.0 3.0 4.0)))
       (bad-bounds (err-key (lambda ()
                              (make-shared-array base
                                                 (lambda (i) (gc) (list 999))
                                                 '(0 1))))))
  (write (list 'e7-e10 eq1 bad-bounds))
  (newline))

;; E9: Reentrant hashx-set! during hashx_rehash must NOT lose newly inserted keys!
(let* ((ht (make-hash-table 3))
       (reentered #f)
       (hfn #f))
  (set! hfn (lambda (k sz)
              (if (and (not reentered) (> sz 3))
                  (begin
                    (set! reentered #t)
                    (hashx-set! (lambda (kk s) (remainder (abs (if (number? kk) kk 0)) s))
                                assoc ht 999 'reentrant-val)))
              (remainder (abs (if (number? k) k 0)) sz)))
  (hashx-set! hfn assoc ht 1 'v1)
  (hashx-set! hfn assoc ht 2 'v2)
  (hashx-set! hfn assoc ht 3 'v3)
  (hashx-set! hfn assoc ht 4 'v4)
  (let ((plain-h (lambda (k s) (remainder (abs (if (number? k) k 0)) s))))
    (write (list 'e9 reentered
                 (hashx-ref plain-h assoc ht 1)
                 (hashx-ref plain-h assoc ht 999)))
    (newline)))

;; E12: Cyclic list in take-right / drop-right / drop-right! with huge k must reject immediately,
;; and 0-stride huge shared arrays in vector-move-left! / vector-move-right! / bit-set*! / bit-count* finish in O(1)!
(let ((cyc (list 1 2 3)))
  (set-cdr! (cddr cyc) cyc)
  (let* ((r1 (err-key (lambda () (take-right cyc 1000000000))))
         (r2 (err-key (lambda () (drop-right cyc 1000000000))))
         (r3 (err-key (lambda () (drop-right! cyc 1000000000))))
         (vsrc (vector 'z))
         (vdst (vector 'a))
         (s-src (make-shared-array vsrc (lambda (i) '(0)) 1000000000))
         (s-dst (make-shared-array vdst (lambda (i) '(0)) 1000000000))
         (bv (bitvector #f #t #f))
         (u32-0 (make-shared-array (u32vector 1) (lambda (i) '(0)) 1000000000)))
    (vector-move-left! s-src 0 1000000000 s-dst 0)
    (let ((after-l (vector-ref vdst 0)))
      (vector-set! vsrc 0 'w)
      (vector-move-right! s-src 0 1000000000 s-dst 0)
      (let* ((after-r (vector-ref vdst 0))
             (cnt (bit-count* bv u32-0 #t)))
        (bit-set*! bv u32-0 #f)
        (write (list 'e12 r1 r2 r3 after-l after-r cnt (bitvector-ref bv 1)))
        (newline)))))

;; E13: restricted-vector-sort! rejects shifted lbnd != 0 array cleanly
(let* ((v (vector 3 1 2))
       (shifted (make-shared-array v (lambda (i) (list (- i 5))) '(5 7)))
       (r (err-key (lambda () (restricted-vector-sort! shifted < 0 3)))))
  (write (list 'e13 r))
  (newline))
