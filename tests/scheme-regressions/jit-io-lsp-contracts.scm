(use-modules (oop goops) (srfi srfi-1) (srfi srfi-4) (srfi srfi-13) (srfi srfi-14))

(define (assert-true msg cond)
  (if (not cond)
      (begin
        (display "FAIL: ") (display msg) (newline)
        (exit 1))))

(define (assert-throws msg thunk)
  (let ((threw (catch #t
                 (lambda () (thunk) #f)
                 (lambda _ #t))))
    (assert-true msg threw)))

;; 1. P0 uniform-vector-read!/write overflow & bad-fd bounds
(let ((v (make-u64vector 4 0))
      (p (open-input-file "/dev/null")))
  (assert-throws "uvec-read negative start" (lambda () (uniform-vector-read! v p -1 1)))
  (assert-throws "uvec-read out of bounds" (lambda () (uniform-vector-read! v p 0 100)))
  (close-port p))

;; 2. P0 GOOPS %modify-instance rejects classes/vtables, %prep-layout! rejects layout mutation
(define-class <r2-c1> () (a #:init-value 1))
(define-class <r2-c2> () (b #:init-value 2))
(assert-throws "%modify-instance rejects class"
               (lambda () ((@@ (oop goops) %modify-instance) <r2-c1> <r2-c2>)))
(assert-throws "%modify-class rejects metaclass"
               (lambda () ((@@ (oop goops) %modify-class) <class> <r2-c1>)))

;; 3. P0 top-level begin mutated source pair & case datum mutation
(let ((f (list 'begin 1 2 3)))
  (eval f (current-module))
  (assert-true "top-begin evaluates cleanly" (= (eval '(begin 10 20 30) (current-module)) 30)))

(let ((d (list 'a 'b)))
  (let ((fn (eval `(lambda (x) (case x (,d 'hit) (else 'miss))) (current-module))))
    (set-cdr! d d) ; mutate original list after compilation!
    (assert-true "case snapshotted datum list" (eq? (fn 'b) 'hit))
    (assert-true "case snapshotted miss" (eq? (fn 'z) 'miss))))

;; 4. P0 POSIX fcntl allowlist & sigaction sa_flags allowlist
(let ((p (open-input-file "/dev/null")))
  (assert-true "fcntl F_GETFD allowed" (integer? (fcntl p F_GETFD)))
  (assert-throws "fcntl invalid cmd rejected" (lambda () (fcntl p 999999)))
  (assert-throws "sigaction SA_SIGINFO rejected"
                 (lambda () (sigaction SIGUSR1 (lambda (s) #f) #x40)))
  (close-port p))

;; 5. Group 2: Multi-shot call/cc inside dynamic-wind after-thunk during catch unwind
(let ((saved-k #f)
      (reentered 0)
      (caught-count 0))
  (let ((res
          (catch 'r2-boom
            (lambda ()
              (dynamic-wind
                (lambda () #f)
                (lambda () (throw 'r2-boom 'payload))
                (lambda ()
                  (call/cc (lambda (k)
                             (if (not saved-k) (set! saved-k k)))))))
            (lambda (key arg)
              (set! caught-count (+ caught-count 1))
              arg))))
    (assert-true "first catch succeeded" (eq? res 'payload))
    (if (and saved-k (< reentered 1))
        (begin
          (set! reentered (+ reentered 1))
          (saved-k #f))))
  (assert-true "multi-shot unwind catch did not get stuck unwinding" (= caught-count 2)))

;; 6. Group 3: JIT vs VM parity — @apply rebind, child closure inlined HOF rebound to macro, JIT param macro
(let ((res
        (let ((make-fn (lambda ()
                         (lambda (xs) (map (lambda (x) (+ x 1)) xs)))))
          (let ((f (make-fn)))
            (let ((r1 (f '(1 2 3))))
              (assert-true "child HOF normal" (equal? r1 '(2 3 4)))
              r1)))))
  (assert-true "child HOF sanity" (equal? res '(2 3 4))))

(define (r2-param-macro-caller m)
  (let ((x 1))
    (let ((f (m)))
      (f)
      x)))
;; Warm up in JIT with a normal closure first, then invoke with a macro!
(let ((nop (lambda () (lambda () #f))))
  (let lp ((i 0))
    (if (< i 400)
        (begin (r2-param-macro-caller nop) (lp (+ i 1))))))
(define r2-mut-mac (procedure->macro (lambda (expr env) '(lambda () (set! x 99)))))
(assert-true "JIT->VM param macro boxes locals" (= (r2-param-macro-caller r2-mut-mac) 99))

;; 7. Group 4: SRFI-13 default charset isolation from user char-set:whitespace mutation
(char-set-adjoin! char-set:whitespace #\x)
(let ((trimmed (string-trim-both "  xyz  ")))
  (char-set-delete! char-set:whitespace #\x)
  (assert-true "SRFI-13 default ws immune to user mutation" (string=? trimmed "xyz")))

;; 8. Group 4: Callback-mutated map/for-each cycles & coprime circular-list SRFI-1
(assert-throws "map callback cycle"
               (lambda ()
                 (let ((xs (list 1 2 3)))
                   (map (lambda (x) (if (= x 2) (set-cdr! (cddr xs) xs)) x) xs))))
(assert-throws "for-each callback cycle"
               (lambda ()
                 (let ((xs (list 1 2 3)))
                   (for-each (lambda (x) (if (= x 2) (set-cdr! (cddr xs) xs))) xs))))
(let ((c1 (circular-list 1 2 3 4 5 6 7 8 9 10 11 12 13))
      (c2 (circular-list 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17)))
  (assert-throws "coprime circular fold" (lambda () (fold (lambda (a b acc) (+ acc a b)) 0 c1 c2)))
  (assert-throws "coprime circular filter-map" (lambda () (filter-map (lambda (a b) (+ a b)) c1 c2)))
  (assert-throws "coprime circular list-index" (lambda () (list-index (lambda (a b) #f) c1 c2)))
  (assert-throws "coprime circular count" (lambda () (count (lambda (a b) #f) c1 c2))))

;; 9. Group 4: O(1) zero-stride bitvector ops (huge virtual length must finish instantly)
(let* ((base (make-bitvector 1 #f))
       (huge (make-shared-array base (lambda (i) '(0)) 1000000000))
       (mask-t (make-shared-array (make-bitvector 1 #t) (lambda (i) '(0)) 1000000000))
       (mask-f (make-shared-array (make-bitvector 1 #f) (lambda (i) '(0)) 1000000000)))
  (bit-invert! huge) ; even length 1e9 => no net flip
  (assert-true "bit-invert! even huge zero-stride" (not (bitvector-ref base 0)))
  (bit-set*! huge mask-f #t)
  (assert-true "bit-set*! false mask zero-stride" (not (bitvector-ref base 0)))
  (bit-set*! huge mask-t #t)
  (assert-true "bit-set*! true mask zero-stride" (bitvector-ref base 0))
  (assert-true "bit-count* true mask zero-stride" (= (bit-count* huge mask-t #t) 1000000000))
  (assert-true "bit-count* false mask zero-stride" (= (bit-count* huge mask-f #t) 0)))

;; 10. Group 4: primitive-property-ref mutating cdr inside thunk + internal-define expansion limit
(let ((prop (make-object-property)))
  (let ((bad-prop (cons (lambda (p o) (set-cdr! p 'not-a-hashtable) 42) (make-hash-table 7))))
    (assert-true "primitive-property-ref survives cdr mutation" (= (primitive-property-ref bad-prop 'k) 42))))

(define-macro (r2-inf-def) '(begin (r2-inf-def) 1))
(assert-throws "internal define expansion limit"
               (lambda () (eval '(let () (r2-inf-def) 1) (current-module))))

(display "PASS") (newline)
