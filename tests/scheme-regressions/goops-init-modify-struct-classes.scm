;; Review R68: src/goops.cpp %initialize-object, get/set_slot_value,
;; create_struct_classes (pre-GOOPS named vtables under GC), and %modify-class

;; Pre-GOOPS named vtables (exercised by create_struct_classes when (oop goops) loads!)
(define pre-vt1 (make-vtable "pw"))
(set-struct-vtable-name! pre-vt1 'pre-struct-a)
(define pre-vt2 (make-vtable "pwpw"))
(set-struct-vtable-name! pre-vt2 'pre-struct-b)
(define pre-s1 (make-struct pre-vt1 0 'hello))

(use-modules (oop goops))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; 1. Pre-GOOPS named struct class association survived create_struct_classes under GC
(write (list 'pre-struct (class-name (class-of pre-s1))))
(newline)

;; 2. %initialize-object on malformed non-pair slot-spec or malformed gns must throw misc-error (not SIGSEGV!)
(define-class <malformed-r68> () (x #:init-value 1))
(let ((orig-slots (slot-ref <malformed-r68> 'slots))
      (orig-gns (slot-ref <malformed-r68> 'getters-n-setters))
      (inst ((@@ (oop goops) %allocate-instance) <malformed-r68> '())))
  (slot-set! <malformed-r68> 'slots '(bare-sym))
  (let ((r1 (err-key (lambda () ((@@ (oop goops) %initialize-object) inst '())))))
    (slot-set! <malformed-r68> 'slots orig-slots)
    (slot-set! <malformed-r68> 'getters-n-setters '((x #f . bad-accessor)))
    (let ((r2 (err-key (lambda () ((@@ (oop goops) %initialize-object) inst '(#:x 5)))))
          (r3 (err-key (lambda () (slot-ref inst 'x))))
          (r4 (err-key (lambda () (slot-set! inst 'x 9)))))
      (slot-set! <malformed-r68> 'getters-n-setters orig-gns)
      (write (list 'malformed-init r1 r2 r3 r4))
      (newline))))

;; 3. %initialize-object with allocating custom getter + init-thunk under GC
(define (churn)
  (let loop ((i 0) (acc '()))
    (if (= i 150) (gc) (loop (+ i 1) (cons (make-string 24 #\m) acc)))))

(define-class <thunk-r68> ()
  (val #:init-value #f)
  (v #:allocation #:virtual
     #:slot-ref (lambda (o)
                  (churn)
                  (let ((cur (slot-ref o 'val)))
                    (if cur cur ((@@ (oop goops) make-unbound)))))
     #:slot-set! (lambda (o x) (slot-set! o 'val x))
     #:init-thunk (lambda () (string-copy "from-thunk"))))

(let ((obj (make <thunk-r68>)))
  (write (list 'thunk-init (slot-ref obj 'v)))
  (newline))

;; 4. Class redefinition (%modify-class) updates instances & invalidates layout/JIT caches
(define-class <redef-r68> ()
  (a #:init-keyword #:a #:init-value 1))

(define inst-r68 (make <redef-r68> #:a 42))
(define-class <redef-r68> ()
  (b #:init-value 100)
  (a #:init-keyword #:a #:init-value 1))

(write (list 'redef (slot-ref inst-r68 'a) (slot-ref inst-r68 'b)))
(newline)
