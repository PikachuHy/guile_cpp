;; Round 2 Regression Suite: Properties, Eq, Sort, Options, Random, Time, Chars & Strings

;; 1. Procedure properties vs object properties separation & non-pair/cyclic safety
(let ()
  ;; 1a: compact closure procedure-properties isolated from object-properties
  (let ((f (lambda (x) (+ x 1))))
    (set-object-properties! f 'not-a-pair)
    (set-procedure-property! f 'r2-tag 'proc-val)
    (let ((p1 (procedure-property f 'r2-tag))
          (o1 (object-properties f)))
      ;; 1b: procedure-with-setter with non-pair & cyclic object-properties
      (let ((pws (make-procedure-with-setter (lambda (x) x) (lambda (x v) v))))
        (set-object-properties! pws 42)
        (let ((pp1 (procedure-properties pws))
              (cyc (list (cons 'a 1))))
          (set-cdr! cyc cyc)
          (set-object-properties! pws cyc)
          (set-procedure-property! pws 'pws-tag 'ok)
          (let ((pp2 (procedure-property pws 'pws-tag))
                (op2 (eq? (object-properties pws) cyc)))
            (write (list 'proc-props p1 o1 (list? pp1) pp2 op2))
            (newline)))))))

;; 2. equal? GOOPS mutation behind tortoise + depth-65 weak-vector / 0-stride / INT64_MIN arrays
(use-modules (oop goops) (ice-9 weak-vector))
(let ()
  ;; 2a: GOOPS equal? mutates cdr of list pair behind tortoise
  (define-class <r2-mut> () (cell #:init-keyword #:cell #:getter r2-cell))
  (define-method (equal? (a <r2-mut>) (b <r2-mut>))
    (set-cdr! (r2-cell a) 'atomic-tail)
    #t)
  (let* ((p1 (list 1 2 3))
         (p2 (list 1 2 3))
         (m1 (make <r2-mut> #:cell p1))
         (m2 (make <r2-mut> #:cell p2)))
    (set-car! (cdr p1) m1)
    (set-car! (cdr p2) m2)
    (let ((r-mut (equal? p1 p2)))
      ;; 2b: depth-65 nested structures exercising equal_iterative
      (define (nest d x)
        (if (= d 0) x (list (nest (- d 1) x))))
      (let* ((wv (make-weak-vector 2 'a))
             (v (vector 'a 'a))
             (r-wv (equal? (nest 70 wv) (nest 70 v)))
             (r-wv-same (equal? (nest 70 wv) (nest 70 (make-weak-vector 2 'a))))
             ;; 0-stride shared array at depth 70
             (base (make-array 7 1))
             (sa1 (make-shared-array base (lambda (i) '(0)) 100000))
             (sa2 (make-shared-array base (lambda (i) '(0)) 100000))
             (r-zstride (equal? (nest 70 sa1) (nest 70 sa2)))
             ;; INT64_MIN-indexed 1-element shared array at depth 70
             (lo (- (expt 2 62)))
             (sm1 (make-shared-array base (lambda (i) '(0)) (list lo lo)))
             (sm2 (make-shared-array base (lambda (i) '(0)) (list lo lo)))
             (r-lo (equal? (nest 70 sm1) (nest 70 sm2))))
        (write (list 'eq-checks r-mut r-wv r-wv-same r-zstride r-lo))
        (newline)))))

;; 3. Sort validation: %sort-finish! bad args and huge 0-stride shared array
(let ()
  (define (expect-err thunk)
    (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) 'err)))
  (let* ((base (make-array 1 1))
         (huge (make-shared-array base (lambda (i) '(0)) 1000000000))
         (e1 (expect-err (lambda () (sort huge <))))
         (e2 (expect-err (lambda () (%sort-finish! 42 '(1 2)))))
         (e3 (expect-err (lambda () (%sort-finish! (vector 1 2) '(1 . 2)))))
         (e4 (expect-err (lambda () (%sort-finish! (vector 1 2) '(1)))))
         (ok (sort (vector 3 1 2) <)))
    (write (list 'sort-checks e1 e2 e3 e4 ok))
    (newline)))

;; 4. Options: circular lists, debug-options stack huge value, read-options-interface 'full
(let ()
  (define (expect-err thunk)
    (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) 'err)))
  (let ((saved-dbg (debug-options))
        (cyc (list 'copy)))
    (set-cdr! cyc cyc)
    (let ((e-cyc (expect-err (lambda () (read-options-interface cyc))))
          (full-ok (pair? (read-options-interface 'full))))
      (debug-options (list 'stack (expt 2 61)))
      ;; Ensure a normal recursive call still works without stack-limit overflow bug
      (let ((s10 (let sum ((n 10)) (if (= n 0) 0 (+ n (sum (- n 1)))))))
        (debug-options saved-dbg)
        (write (list 'options-checks e-cyc full-ok s10))
        (newline)))))

;; 5. random:normal-vector! on INT64_MAX-bounded 1-element shared array
(let* ((hi (- (expt 2 62) 1))
       (base (make-f64vector 1 0.0))
       (sa (make-shared-array base (lambda (i) '(0)) (list hi hi))))
  (random:normal-vector! sa (seed->random-state 12345))
  (write (list 'random-max-bound (real? (array-ref sa hi))))
  (newline))

;; 6. strftime with extreme negative gmtoff (INT64_MIN boundary)
(let ((tm (gmtime 0)))
  (set-tm:gmtoff tm (- (expt 2 63)))
  (let ((s (catch #t
             (lambda () (string? (strftime "%Y-%m-%d" tm)))
             (lambda (k . a) 'err))))
    (write (list 'stime-gmtoff s))
    (newline)))

;; 7. char-ci<? vs string-ci<? Guile 1.8.8 semantics
(write (list 'ci-cmp
             (char-ci<? #\_ #\a)
             (char-ci<=? #\_ #\a)
             (char-ci>? #\_ #\a)
             (char-ci>=? #\_ #\a)
             (string-ci<? "_" "a")))
(newline)

;; 8. Mutable empty strings are distinct and do not share object properties
(let ((s1 (make-string 0))
      (s2 (make-string 0))
      (s3 (string))
      (s4 (string)))
  (set-object-property! s1 'r2-str-prop 'only-s1)
  (write (list 'empty-strings
               (eq? s1 s2)
               (eq? s3 s4)
               (object-property s1 'r2-str-prop)
               (object-property s2 'r2-str-prop)
               (equal? s1 s2)))
  (newline))
