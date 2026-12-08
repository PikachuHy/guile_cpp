;; Review Round 14: src/list.cpp contracts, append! self-cycle guard, and GC rooting

(use-modules (oop goops))

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'no-error)
    (lambda (k . a)
      (list k (if (pair? a) (car a) #f)
              (if (and (pair? a) (pair? (cdr a)) (pair? (cddr a)) (pair? (cdddr a)))
                  (cadddr a)
                  #f)))))

;; 1. list-ref / list-set! / list-cdr-set! must throw wrong-type-arg on non-pair / improper tail,
;;    while still throwing out-of-range on empty list / short proper list and negative indices.
(write (list 'list-ref-contracts
             (err-info (lambda () (list-ref 42 0)))
             (err-info (lambda () (list-ref (cons 1 2) 1)))
             (err-info (lambda () (list-ref (cons 1 2) 5)))
             (err-info (lambda () (list-ref '() 0)))
             (err-info (lambda () (list-ref '(1 2) 5)))
             (err-info (lambda () (list-ref '(1 2) -1)))))
(newline)

(write (list 'list-set-contracts
             (err-info (lambda () (list-set! 42 0 'x)))
             (err-info (lambda () (list-set! (cons 1 2) 1 'x)))
             (err-info (lambda () (list-set! (cons 1 2) 4 'x)))
             (err-info (lambda () (list-set! '() 0 'x)))
             (err-info (lambda () (list-set! (list 1 2) 5 'x)))
             (err-info (lambda () (list-cdr-set! 42 0 'x)))
             (err-info (lambda () (list-cdr-set! (cons 1 2) 1 'x)))
             (err-info (lambda () (list-cdr-set! '() 0 'x)))
             (err-info (lambda () (list-cdr-set! (list 1 2) 5 'x)))))
(newline)

;; 2. append! with shared-suffix non-final lists must reject cleanly without hanging or mutating
(let* ((a (list 1 2))
       (b (cdr a))
       (e1 (err-info (lambda () (append! a a (list 3)))))
       (e2 (err-info (lambda () (append! a b (list 3))))))
  (write (list 'append!-shared-suffix (car e1) (car e2) a b)))
(newline)

;; 3. GOOPS equal? / eqv? callbacks triggering (gc) inside list/alist ops
(define-class <r14-key> ()
  (id #:init-keyword #:id #:getter r14-id))

(define-method (equal? (a <r14-key>) (b <r14-key>))
  (gc)
  (= (r14-id a) (r14-id b)))

(define-method (eqv? (a <r14-key>) (b <r14-key>))
  (gc)
  (= (r14-id a) (r14-id b)))

(let* ((k1 (make <r14-key> #:id 1))
       (k2 (make <r14-key> #:id 2))
       (k3 (make <r14-key> #:id 3))
       (k2b (make <r14-key> #:id 2))
       (k9 (make <r14-key> #:id 9))
       (al (list (cons k1 'one) (cons k2 'two) (cons k3 'three)))
       (al2 (list (cons k1 'one) (cons k2 'two) (cons k3 'three)))
       (al3 (list (cons k1 'one) (cons k2 'two) (cons k3 'three))))
  (gc)
  (let* ((r-assoc (cdr (assoc k2b al)))
         (r-assv (cdr (assv k2b al)))
         (r-aref (assoc-ref al k2b))
         (r-vref (assv-ref al k2b))
         (al-set (assoc-set! al2 k9 'nine))
         (r-set-new (assoc-ref al-set k9))
         (al-rem (assoc-remove! al3 k2b))
         (r-rem-len (length al-rem))
         (lst (list k1 k2 k3 k2))
         (r-mem (length (member k2b lst)))
         (r-del (length (delete k2b lst)))
         (r-del! (length (delete! k2b (list k1 k2 k3 k2))))
         (r-del1! (length (delete1! k2b (list k1 k2 k3 k2)))))
    (write (list 'goops-gc-ops
                 r-assoc r-assv r-aref r-vref r-set-new r-rem-len
                 r-mem r-del r-del! r-del1!))))
(newline)

;; 4. Multi-allocation list helpers under GC pressure
(let* ((xs (list 1 2 3 4 5 6 7 8))
       (rev (reverse xs))
       (app (append (list 1 2 3) (list 4 5) (list 6 7 8)))
       (cp (list-copy (cons 1 (cons 2 3))))
       (cs (cons* 1 2 3 4))
       (ml (make-list 8 'z))
       (ac (acons 'k 'v '((a . 1))))
       (tr (copy-tree (list (list 1 2) (vector 3 (cons 4 5)) (cons 6 7)))))
  (write (list 'list-alloc-ops
               (equal? rev '(8 7 6 5 4 3 2 1))
               (equal? app '(1 2 3 4 5 6 7 8))
               (equal? cp '(1 2 . 3))
               (equal? cs '(1 2 3 . 4))
               (equal? ml '(z z z z z z z z))
               (equal? ac '((k . v) (a . 1)))
               (equal? tr (list '(1 2) (vector 3 '(4 . 5)) '(6 . 7))))))
(newline)
