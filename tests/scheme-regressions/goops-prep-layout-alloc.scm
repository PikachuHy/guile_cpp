;; Review R65: src/goops.cpp %prep-layout!, i_get_keyword, wrap_init_instance,
;; and %allocate-instance safety & GC rooting
;; 1. %prep-layout! with odd-length / improper slot options must throw misc-error
;;    (not crash/loop in i_get_keyword when len is odd or -1!)
;; 2. %prep-layout! when nfields mismatches instance-allocated slots (i != n) or
;;    negative gns_size must throw misc-error (not install NUL-corrupted layout!)
;; 3. %allocate-instance on freshly allocated classes & generic functions under GC

(use-modules (oop goops))

(define prep-layout! (@@ (oop goops) %prep-layout!))
(define alloc-inst (@@ (oop goops) %allocate-instance))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; 1. %prep-layout! with nfields larger than actual slots (leaves NUL bytes in layout!)
(define-class <bad-nfields-r65> () (x #:init-value 1))
(let ((orig-nf (slot-ref <bad-nfields-r65> 'nfields)))
  (slot-set! <bad-nfields-r65> 'nfields (+ orig-nf 2))
  (let ((r (err-key (lambda () (prep-layout! <bad-nfields-r65>)))))
    (slot-set! <bad-nfields-r65> 'nfields orig-nf)
    (prep-layout! <bad-nfields-r65>)
    (write (list 'short-layout r))
    (newline)))

;; 2. %prep-layout! with odd-length slot option list (crashes i_get_keyword before fix!)
(define-class <bad-opt-r65> () (x #:init-value 1))
(let ((orig-slots (slot-ref <bad-opt-r65> 'slots)))
  (slot-set! <bad-opt-r65> 'slots '((x #:class)))
  (let ((r1 (err-key (lambda () (prep-layout! <bad-opt-r65>)))))
    (slot-set! <bad-opt-r65> 'slots '((x . 99)))
    (let ((r2 (err-key (lambda () (prep-layout! <bad-opt-r65>)))))
      (slot-set! <bad-opt-r65> 'slots orig-slots)
      (prep-layout! <bad-opt-r65>)
      (write (list 'bad-slot-opts r1 r2))
      (newline))))

;; 3. %allocate-instance on regular class, generic class, and metaclass under GC
(define-class <fresh-r65> () (a #:init-value 10) (b #:init-value 20))
(let* ((o (alloc-inst <fresh-r65> '()))
       (g (alloc-inst <generic> '()))
       (c (alloc-inst <class> '())))
  (write (list (instance? o) (instance? g) (instance? c) ((@@ (oop goops) pure-generic?) g)))
  (newline))
