;; Regression Suite: Refactoring 3 — Multi-shot call/cc in ALL SRFI-14 HOFs,
;; port-for-each, core filter/filter!, plus hashx-* stack-growth/GC/rehash & object->string.
(use-modules (srfi srfi-14))

(define (expect-err thunk)
  (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) k)))

;; 1. SRFI-14 HOFs multi-shot call/cc re-entry & isolation
(let ((cs (string->char-set "abc")))
  ;; 1a: char-set-count
  (let ((saved #f) (outs '()))
    (let ((r (char-set-count
              (lambda (ch)
                (if (and (char=? ch #\b) (not saved))
                    (call/cc (lambda (k) (set! saved k) #t))
                    (char=? ch #\a)))
              cs)))
      (set! outs (cons r outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #f)))
    (write (list 'cs-count (reverse outs)))
    (newline))

  ;; 1b: char-set-every
  (let ((saved #f) (outs '()))
    (let ((r (char-set-every
              (lambda (ch)
                (if (and (char=? ch #\b) (not saved))
                    (call/cc (lambda (k) (set! saved k) 'ok-b))
                    'ok))
              cs)))
      (set! outs (cons r outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #f)))
    (write (list 'cs-every (reverse outs)))
    (newline))

  ;; 1c: char-set-any
  (let ((saved #f) (outs '()))
    (let ((r (char-set-any
              (lambda (ch)
                (if (and (char=? ch #\b) (not saved))
                    (call/cc (lambda (k) (set! saved k) 'hit-1))
                    #f))
              cs)))
      (set! outs (cons r outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #f)))
    (write (list 'cs-any (reverse outs)))
    (newline))

  ;; 1d: char-set-fold
  (let ((saved #f) (outs '()))
    (let ((r (char-set-fold
              (lambda (ch acc)
                (if (and (char=? ch #\b) (not saved))
                    (cons (call/cc (lambda (k) (set! saved k) #\X)) acc)
                    (cons ch acc)))
              '()
              cs)))
      (set! outs (cons (list->string (reverse r)) outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #\Y)))
    (write (list 'cs-fold (reverse outs)))
    (newline))

  ;; 1e: char-set-for-each
  (let ((saved #f) (log '()))
    (char-set-for-each
     (lambda (ch)
       (if (and (char=? ch #\b) (not saved))
           (set! log (cons (call/cc (lambda (k) (set! saved k) 'b1)) log))
           (set! log (cons ch log))))
     cs)
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k 'b2)))
    (write (list 'cs-foreach (reverse log)))
    (newline))

  ;; 1f: char-set-map multi-shot produces TWO completely independent char-sets
  (let ((saved #f) (outs '()))
    (let ((r (char-set-map
              (lambda (ch)
                (if (and (char=? ch #\b) (not saved))
                    (call/cc (lambda (k) (set! saved k) #\X))
                    ch))
              cs)))
      (set! outs (cons (list (char-set-contains? r #\X)
                             (char-set-contains? r #\Y)
                             (char-set-size r))
                       outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #\Y)))
    (write (list 'cs-map (reverse outs)))
    (newline))

  ;; 1g: char-set-filter multi-shot produces TWO completely independent char-sets
  (let ((saved #f) (outs '()))
    (let ((r (char-set-filter
              (lambda (ch)
                (if (and (char=? ch #\b) (not saved))
                    (call/cc (lambda (k) (set! saved k) #t))
                    (char=? ch #\a)))
              cs)))
      (set! outs (cons (list (char-set-contains? r #\a)
                             (char-set-contains? r #\b)
                             (char-set-size r))
                       outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #f)))
    (write (list 'cs-filter (reverse outs)))
    (newline))

  ;; 1h: char-set-filter!
  (let ((saved #f) (dst (string->char-set "z")) (outs '()))
    (let ((r (char-set-filter!
              (lambda (ch)
                (if (and (char=? ch #\b) (not saved))
                    (call/cc (lambda (k) (set! saved k) #t))
                    (char=? ch #\a)))
              cs
              dst)))
      (set! outs (cons (list (eq? r dst) (char-set-size r)) outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #f)))
    (write (list 'cs-filter! (reverse outs)))
    (newline))

  ;; 1i: char-set-unfold multi-shot + upfront validation
  (let ((saved #f) (outs '()))
    (let ((r (char-set-unfold
              (lambda (n) (>= n 3))
              (lambda (n)
                (if (and (= n 1) (not saved))
                    (call/cc (lambda (k) (set! saved k) #\M))
                    (integer->char (+ 97 n))))
              (lambda (n) (+ n 1))
              0)))
      (set! outs (cons (list (char-set-contains? r #\M)
                             (char-set-contains? r #\N)
                             (char-set-size r))
                       outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #\N)))
    (write (list 'cs-unfold
                 (reverse outs)
                 (expect-err (lambda () (char-set-unfold 1 integer->char 1+ 0)))
                 (expect-err (lambda () (char-set-unfold (lambda (x) #t) 2 1+ 0)))
                 (expect-err (lambda () (char-set-unfold (lambda (x) #t) integer->char 3 0)))
                 (expect-err (lambda () (char-set-unfold (lambda (x) #t) integer->char 1+ 0 'bad)))
                 (expect-err (lambda () (char-set-unfold! (lambda (x) #t) integer->char 1+ 0 'bad)))))
    (newline)))

;; 2. port-for-each multi-shot call/cc & arg validation
(let* ((p2 (open-input-string "p2"))
       (p1 (open-input-string "p1"))
       (saved #f)
       (runs 0))
  (port-for-each
   (lambda (p)
     (if (and (eq? p p1) (not saved))
         (call/cc (lambda (k) (set! saved k) #f)))
     (if (eq? p p2)
         (set! runs (+ runs 1)))))
  (if (procedure? saved)
      (let ((k saved)) (set! saved 'done) (k #f)))
  (close-input-port p1)
  (close-input-port p2)
  (write (list 'port-foreach runs (expect-err (lambda () (port-for-each 42)))))
  (newline))

;; 3. Core filter & filter! multi-shot call/cc + stack growth
(let ()
  (define (deep n) (if (= n 0) 0 (+ 1 (deep (- n 1)))))
  (let ((saved #f) (outs '()))
    (let ((r (filter
              (lambda (x)
                (deep 400)
                (if (and (= x 2) (not saved))
                    (call/cc (lambda (k) (set! saved k) #t))
                    (odd? x)))
              '(1 2 3 4))))
      (set! outs (cons r outs)))
    (if (procedure? saved)
        (let ((k saved)) (set! saved 'done) (k #f)))
    (let ((r2 (filter! (lambda (x) (deep 400) (even? x)) (list 1 2 3 4 5 6))))
      (write (list 'core-filter (reverse outs) r2))
      (newline))))

;; 4. hashx-* stack-growth + GC + rehash + module obarray coherency
(let ()
  (define (deep n) (if (= n 0) 0 (+ 1 (deep (- n 1)))))
  (let ((ht (make-hash-table 3))
        (hfn (lambda (k sz) (deep 500) (gc) (hashq k sz)))
        (afn (lambda (k al) (deep 500) (gc) (assq k al))))
    (hashx-set! hfn afn ht 'k1 'v1)
    (hashx-set! hfn afn ht 'k2 'v2)
    (hashx-set! hfn afn ht 'k3 'v3)
    (hashx-set! hfn afn ht 'k4 'v4)
    (let ((r1 (hashx-ref hfn afn ht 'k2))
          (h1 (hashx-get-handle hfn afn ht 'k3))
          (h2 (hashx-create-handle! hfn afn ht 'k5 'v5))
          (rm (hashx-remove! hfn afn ht 'k1))
          (after-rm (hashx-ref hfn afn ht 'k1 'gone)))
      ;; Also verify hashx-set! / hashx-remove! on module obarray updates mod_var_cache
      (let* ((m (make-module 31 (list (resolve-interface '(guile)))))
             (ob (module-obarray m)))
        (eval '(define hx-v 10) m)
        (let ((mv1 (eval 'hx-v m)))
          (hashx-set! hashq assq ob 'hx-v (make-variable 77))
          (let ((mv2 (eval 'hx-v m)))
            (hashx-remove! hashq assq ob 'hx-v)
            (let ((mv3 (expect-err (lambda () (eval 'hx-v m)))))
              (write (list 'hashx-stress r1 h1 h2 rm after-rm mv1 mv2 mv3))
              (newline))))))))

;; 5. object->string GC safety + arg validation
(let ((s (object->string '(1 2 3) (lambda (x p) (gc) (gc) (write x p))))
      (e (expect-err (lambda () (object->string 1 42)))))
  (write (list 'obj-to-str s e))
  (newline))
