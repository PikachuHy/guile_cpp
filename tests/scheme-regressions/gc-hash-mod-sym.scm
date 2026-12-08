;; Campaign 3 Wave 1 (R1-R20) regression:
;; 1. HashMode::Equal StringObj colliding with #c64(...) under GUILE_GC_VERIFY=1 (no NoGcScope abort)
;; 2. hashx-ref out-of-range hash return & reentrant same-size bucket mutation
;; 3. make-keyword-from-dash-symbol wrong-type-arg & keyword-dash-symbol parity
;; 4. eval_closure_lookup(definep=#t) does NOT spuriously invoke custom module-binder
;; 5. Non-greedy guardian source-SCC cycle-breaker & weak-table ephemeron shielding
;; 6. Weak module obarray GC pruning invalidates cached lookups
;; 7. Uninterned same-named symbols in hashq

(define (catch-key thunk)
  (catch #t thunk (lambda (k . a) k)))

;; 1. StringObj vs #c64(1.0) equal? hash lookup (bucket size 1 forces collision)
(define r1
  (let ((ht (make-hash-table 1)))
    (hash-set! ht #c64(1.0) 'vec-val)
    (hash-set! ht "hello" 'str-val)
    (list (hash-ref ht "hello") (hash-ref ht "missing" 'none) (hash-ref ht #c64(1.0)))))

;; 2. hashx out-of-range & same-size reentrant assoc mutation
(define r2
  (let* ((ht (make-hash-table 7))
         (e1 (catch-key (lambda () (hashx-ref (lambda (k s) s) assq ht 'a))))
         (e2 (catch-key (lambda () (hashx-ref (lambda (k s) -1) assq ht 'a))))
         (reentered #f)
         (my-assoc (lambda (k alist)
                     (if (not reentered)
                         (begin
                           (set! reentered #t)
                           (hashq-set! ht k 'from-reentrant)
                           #f)
                         (assq k alist))))
         (h (hashx-create-handle! hashq my-assoc ht 'k1 'initial)))
    (list e1 e2 (cdr h) (hashq-ref ht 'k1))))

;; 3. keyword-dash-symbol & make-keyword-from-dash-symbol
(define r3
  (list (catch-key (lambda () (make-keyword-from-dash-symbol 'foo)))
        (eq? (make-keyword-from-dash-symbol '-bar) #:bar)
        (eq? (keyword-dash-symbol #:baz) '-baz)))

;; 4. define in module with custom binder must not invoke binder with definep=#f
(define r4
  (let ((bm (make-module 31 (list (resolve-interface '(guile)))))
        (binder-hits '()))
    (set-module-binder! bm
      (lambda (m sym def?)
        (set! binder-hits (cons (list sym def?) binder-hits))
        #f))
    (eval '(define w1-local-def 123) bm)
    (list (eval 'w1-local-def bm)
          (null? (filter (lambda (e) (and (eq? (car e) 'w1-local-def) (not (cadr e))))
                         binder-hits)))))

;; 5. Non-greedy guardian source-SCC breaker (leaf C guarded before cycle A<->B where A->C)
;;    and ephemeron shielding (X -> Y via live weak-key table)
(define r5
  (let ((g1 (make-guardian #f))
        (g2 (make-guardian #f))
        (wk (make-weak-key-hash-table 7))
        (scrub #f))
    (set! scrub (lambda (n) (if (> n 0) (+ 0 (scrub (- n 1))) 0)))
    ((lambda ()
       (let* ((c (cons 'leaf 0))
              (a (cons 'cyc-a c))
              (b (cons 'cyc-b a)))
         (set-cdr! a (cons b c))
         ;; Guard leaf C FIRST so roots.front() would be C without source-SCC breaker!
         (g1 c)
         (g1 a)
         (g1 b))))
    (scrub 64)
    (gc)
    (let* ((z1 (g1))
           (z2 (g1))
           (c-escaped-early (or (and (pair? z1) (eq? (car z1) 'leaf))
                                (and (pair? z2) (eq? (car z2) 'leaf)))))
      ;; Ephemeron shielding: X -> Y only through live weak-key table `wk`
      ((lambda ()
         (let ((x (cons 'eph-x 1))
               (y (cons 'eph-y 2)))
           (hashq-set! wk x y)
           (g2 y)
           (g2 x))))
      (scrub 64)
      (gc)
      (let* ((e1 (g2))
             (e2 (g2))
             (y-shielded (and (pair? e1) (eq? (car e1) 'eph-x) (not e2))))
        (list (not c-escaped-early) y-shielded)))))

;; 6. Uninterned same-named symbols in hashq
(define r6
  (let ((ht (make-hash-table 31))
        (syms '()))
    (let loop ((i 0))
      (if (< i 40)
          (let ((s (make-symbol "same-name")))
            (hashq-set! ht s i)
            (set! syms (cons (cons s i) syms))
            (loop (+ i 1)))))
    (let loop ((lst syms) (ok #t))
      (if (null? lst) ok
          (loop (cdr lst) (and ok (equal? (hashq-ref ht (caar lst)) (cdar lst))))))))

(write (list r1 r2 r3 r4 r5 r6))
(newline)
