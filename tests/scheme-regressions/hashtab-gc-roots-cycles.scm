;; Review R61: src/hashtab.cpp GC rooting & cyclic legacy-bucket safety
;; 1. %hash-snapshot-handles (hash-for-each / hash-fold / hash-count) on cyclic
;;    legacy vector hash-table bucket must terminate (not hang/OOM)
;; 2. hash-set! / hash-ref / hash-remove! with allocating GOOPS equal? + GC
;;    on freshly allocated nursery hash tables and values
;; 3. hashx-set! rehash with allocating custom hash function + GC
;; 4. hashx-remove! on cyclic legacy vector bucket must terminate

(use-modules (oop goops))

;; 1. Cyclic legacy vector bucket in hash-for-each / hash-fold / hash-count / hashx-remove!
(let* ((v (make-vector 1 '()))
       (c (cons (cons 'a 1) '())))
  (set-cdr! c c)
  (vector-set! v 0 c)
  (let ((seen '()))
    (hash-for-each (lambda (k val) (set! seen (cons (cons k val) seen))) v)
    (let ((cnt (hash-count (lambda (k v) #t) v))
          (rem (hashx-remove! (lambda (k sz) 0)
                              (lambda (k al) (cons 'missing 99))
                              v 'missing)))
      (write (list seen cnt rem))
      (newline))))

;; 2. Fresh nursery hash table + allocating GOOPS equal? + GC inside hash-set!/hash-ref/hash-remove!
(define-class <hk> ()
  (id #:init-keyword #:id #:accessor hk-id))

(define (churn)
  (let loop ((i 0) (acc '()))
    (if (= i 150) (gc) (loop (+ i 1) (cons (make-string 24 #\z) acc)))))

(define-method (equal? (a <hk>) (b <hk>))
  (churn)
  (= (hk-id a) (hk-id b)))

(let ((ht (make-hash-table 31)))
  (hash-set! ht (make <hk> #:id 1) (string-copy "v1"))
  (hash-set! ht (make <hk> #:id 2) (string-copy "v2"))
  ;; Update existing key with fresh nursery string value while GOOPS equal? triggers GC
  (hash-set! ht (make <hk> #:id 1) (string-copy "v1-updated"))
  (let* ((r1 (hash-ref ht (make <hk> #:id 1)))
         (r2 (hash-ref ht (make <hk> #:id 2)))
         (rm (hash-remove! ht (make <hk> #:id 1)))
         (r1-after (hash-ref ht (make <hk> #:id 1) 'gone)))
    (write (list r1 r2 (and (pair? rm) (cdr rm)) r1-after))
    (newline)))

;; 3. hashx-set! triggering rehash with custom hash fn that allocates & forces GC
(let ((ht (make-hash-table 31))
      (hfn (lambda (k sz)
             (if (and (integer? k) (= (modulo k 10) 0)) (churn))
             (modulo k sz))))
  (let loop ((i 0))
    (if (< i 45)
        (begin
          (hashx-set! hfn assv ht i (string-append "val-" (number->string i)))
          (loop (+ i 1)))))
  (let ((ok #t))
    (let loop ((i 0))
      (if (< i 45)
          (begin
            (if (not (equal? (hashx-ref hfn assv ht i)
                             (string-append "val-" (number->string i))))
                (set! ok #f))
            (loop (+ i 1)))))
    (write (list 'hashx-rehash ok))
    (newline)))
