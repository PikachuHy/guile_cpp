;; Permanent regression tests for P0/P1 memory safety, callback stack-arg UAF,
;; StringBuf compaction, array bounds, soft-port safety, and re-entrant print depth.
(use-modules (oop goops) (srfi srfi-60))

(define (catch-key thunk)
  (catch #t thunk (lambda (k . _) k)))

;; 1. %validate-proper-list: non-NUL shared substring + StringBuf compaction
(let* ((backing (string-copy "prefix-myfunc-suffix"))
       (sub (make-shared-substring backing 7 13))
       (res (catch 'wrong-type-arg
              (lambda ()
                (%validate-proper-list sub 2 '(1 . 2)))
              (lambda (k subr . rest) (list k subr)))))
  (write (list 'validate-shared-sub res)) (newline))

;; 2. Internal %array-prepare-iter / %array-step-args / %array-step-write! bounds, type & overflow checks
(let ((r1 (catch-key (lambda () (%array-step-write! 42 0 0))))
      (r2 (catch-key (lambda () (%array-step-args 42 0))))
      (r3 (catch-key (lambda () (%array-step-write! (vector 0 0 (vector 1 2) 0 #f 2 1 0) 99 'x))))
      (r4 (catch-key (lambda () (%array-step-write! (vector 0 0 (vector 1 2) 0 #f 2 1 0) -1 'x))))
      (r5 (catch-key (lambda () (%array-prepare-iter 99 "bad" + '(#(1))))))
      (r6 (catch-key (lambda () (%array-prepare-iter 0 "bad" + '()))))
      ;; Forged %array-step-args meta vectors: k<0, dlen=0, short meta, signed overflow
      (r7 (catch-key (lambda () (%array-step-args (vector 0 0 (vector 1) 0 #f 1 1 0 0 1 1) -1))))
      (r8 (catch-key (lambda () (%array-step-args (vector 0 0 (vector 1) 0 #f 1 1 0 0 0 1) 0))))
      (r9 (catch-key (lambda () (%array-step-args (vector 0 0 (vector 1) 0 #f 1 1 1) 0))))
      (r10 (catch-key (lambda () (%array-step-args (vector 2 0 (vector 1) 0 #f 2 1 0 9223372036854775807 2 1) 1))))
      (r11 (catch-key (lambda () (%array-step-args (vector 0 0 (vector 1) 9223372036854775807 #f 2 1 0 0 2 1) 1)))))
  (write (list 'array-internal-bounds r1 r2 r3 r4 r5 r6 r7 r8 r9 r10 r11)) (newline))

;; 3. enclose-array real INT64_MAX ubnd, 0-stride u8vector->list cap, and integer->list cap
(let* ((a (make-array 0 (list 9223372036854775807 9223372036854775807) 2))
       (enc (enclose-array a 1))
       (u1 (u8vector 7))
       (sh0 (make-shared-array u1 (lambda (i) '(0)) (list 0 200000000)))
       (uvec-cap (catch-key (lambda () (u8vector->list sh0))))
       (i2l-cap (catch-key (lambda () (integer->list 1 200000000)))))
  (write (list 'array-ubnd-cap (array-dimensions enc) uvec-cap i2l-cap)) (newline))

;; 4. GOOPS variadic +, -, *, /, =, <, eqv?, equal? + slot-bound?/slot-exists?/slot-ref-using-class
;;    with REAL eng.stack reallocation (> 131,072 slots!) & GC inside methods + class redefinition!
(define (grow-bc-stack n)
  (let ((l0 0) (l1 1) (l2 2) (l3 3) (l4 4) (l5 5) (l6 6) (l7 7)
        (l8 8) (l9 9) (l10 10) (l11 11) (l12 12) (l13 13) (l14 14) (l15 15)
        (l16 16) (l17 17) (l18 18) (l19 19) (l20 20) (l21 21) (l22 22) (l23 23))
    (if (= n 0)
        (+ l0 l1 l2 l3 l4 l5 l6 l7 l8 l9 l10 l11 l12 l13 l14 l15 l16 l17 l18 l19 l20 l21 l22 l23)
        (+ 1 (grow-bc-stack (- n 1))))))

(define stack-grown #f)
(define (force-eng-stack-realloc!)
  (if (not stack-grown)
      (begin
        (set! stack-grown #t)
        (grow-bc-stack 5600)))
  (gc))

(define-class <numbox> ()
  (val #:init-keyword #:val #:getter numbox-val))

(define-method (+ (a <numbox>) (b <numbox>))
  (force-eng-stack-realloc!)
  (make <numbox> #:val (+ (numbox-val a) (numbox-val b))))
(define-method (+ (a <numbox>) (b <integer>))
  (make <numbox> #:val (+ (numbox-val a) b)))
(define-method (- (a <numbox>) (b <numbox>))
  (gc)
  (make <numbox> #:val (- (numbox-val a) (numbox-val b))))
(define-method (* (a <numbox>) (b <numbox>))
  (gc)
  (make <numbox> #:val (* (numbox-val a) (numbox-val b))))
(define-method (/ (a <numbox>) (b <numbox>))
  (gc)
  (make <numbox> #:val (/ (numbox-val a) (numbox-val b))))
(define-method (= (a <numbox>) (b <numbox>))
  (gc)
  (= (numbox-val a) (numbox-val b)))
(define-method (< (a <numbox>) (b <numbox>))
  (gc)
  (< (numbox-val a) (numbox-val b)))
(define-method (eqv? (a <numbox>) (b <numbox>))
  (gc)
  (= (numbox-val a) (numbox-val b)))
(define-method (equal? (a <numbox>) (b <numbox>))
  (gc)
  (= (numbox-val a) (numbox-val b)))

;; Redefined class + unbound slot to exercise test_change_class & slot-unbound callbacks
(define-class <redef-box> ()
  (x #:init-keyword #:x))
(define rbox-inst (make <redef-box> #:x 77))
(define-class <redef-box> ()
  (x #:init-keyword #:x)
  (y #:init-keyword #:y))

(let ((b1 (make <numbox> #:val 1))
      (b2 (make <numbox> #:val 2))
      (b3 (make <numbox> #:val 3))
      (b4 (make <numbox> #:val 4))
      (b24 (make <numbox> #:val 24)))
  (write (list 'goops-variadic
               (numbox-val (+ b1 b2 b3 b4 10))
               (numbox-val (- b4 b1 b2))
               (numbox-val (* b2 b3 b4))
               (numbox-val (/ b24 b4 b3))
               (= b2 (make <numbox> #:val 2) (make <numbox> #:val 2))
               (< b1 b2 b3 b4)
               (eqv? b2 (make <numbox> #:val 2) (make <numbox> #:val 2))
               (equal? b3 (make <numbox> #:val 3) (make <numbox> #:val 3))
               (slot-bound? rbox-inst 'x)
               (slot-bound? rbox-inst 'y)
               (slot-exists? rbox-inst 'y)
               (slot-exists? rbox-inst 'nope)
               (slot-ref-using-class <redef-box> rbox-inst 'x)
               (catch-key (lambda () (slot-ref-using-class <redef-box> rbox-inst 'y)))))
  (newline))

;; 5. Soft port: mutating a PortKind::File port's filename during port_puts, plus seek/fsync rejection
(let* ((flushed 0)
       (writes 0)
       (fp (open-input-file "/dev/null"))
       (sp (make-soft-port
             (vector (lambda (c) (set! writes (+ writes 1)))
                     (lambda (s)
                       (set! writes (+ writes 1))
                       (set-port-filename! fp (string-append "mutated-file-port-name-" (number->string writes)))
                       (gc))
                     (lambda () (set! flushed (+ flushed 1)))
                     #f #f)
             "w")))
  (set-port-filename! fp "original-file-port-filename-long-enough-for-heap-alloc-0123456789")
  (display fp sp)
  (close-port fp)
  (let ((r-seek (catch-key (lambda () (seek sp 0 SEEK_CUR))))
        (r-fsync (catch-key (lambda () (fsync sp)))))
    (write (list 'soft-port-safety (> writes 0) flushed r-seek r-fsync)) (newline)))

;; 6. select with fd >= FD_SETSIZE raises system-error; select with live SIGALRM stays safe
(let ((r-big (catch-key (lambda () (select (list 2000) '() '() 0))))
      (r-ok (select '() '() '() 0))
      (sig-seen #f))
  (let ((r-sig
          (dynamic-wind
            (lambda ()
              (sigaction SIGALRM (lambda (s) (set! sig-seen #t))))
            (lambda ()
              (raise SIGALRM)
              (select '() '() '() 0))
            (lambda ()
              (sigaction SIGALRM #f)))))
    (write (list 'select-safety r-big r-ok sig-seen r-sig)) (newline)))

;; 7. Re-entrant custom struct printer depth cutoff + truncated-print with GOOPS eqv?
(let* ((rec-vt #f))
  (set! rec-vt
        (make-vtable-vtable "pr" 0
          (lambda (obj port)
            (display "(" port)
            (write (make-struct rec-vt 0 (+ (struct-ref obj 0) 1)) port)
            (display ")" port))))
  (let* ((s (object->string (make-struct rec-vt 0 0) write))
         (tp (call-with-output-string
               (lambda (p)
                 (truncated-print "hello-world-long-string" #:port p #:width 8 #:display? #t)))))
    (write (list 'print-depth-cap (> (string-length s) 100) (not (not (string-contains s "..."))) tp))
    (newline)))

;; 8. hashx-set! / hashx-create-handle! when assoc grows the hash table on BOTH 1st and 2nd assoc calls
(let* ((ht (make-hash-table 3))
       (grows 0)
       (fill-id 0)
       (my-assoc (lambda (k alist)
                   (if (< grows 2)
                       (begin
                         (set! grows (+ grows 1))
                         (do ((i 0 (+ i 1))) ((= i 32))
                           (set! fill-id (+ fill-id 1))
                           (hashq-set! ht (string->symbol (string-append "fill-" (number->string fill-id))) fill-id))))
                   (assq k alist))))
  (hashx-set! hashq my-assoc ht 'target-key 777)
  (let ((v (hashx-ref hashq assq ht 'target-key)))
    (set! grows 0)
    (let ((h (hashx-create-handle! hashq my-assoc ht 'target-key-2 888)))
      (write (list 'hashx-grow-during-assoc v (cdr h) (hashx-ref hashq assq ht 'target-key-2)))
      (newline))))
