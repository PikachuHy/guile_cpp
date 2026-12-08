;; Round 8 regression test:
;; 1. hash-ref / hash-set! / hash-remove! honor GOOPS equal? on fixnum & symbol keys
;; 2. hash-fold / hash-for-each / hash-map->list / hash-count / hash-clear! / hashx-* accept vector hash tables
;; 3. destroy-guardian! releases already-collected zombies so they are not permanently pinned across GC

(use-modules (oop goops))

;; 1. GOOPS equal? matching <r8-box> against fixnum & symbol in hash-table
(define-class <r8-box> ()
  (val #:init-keyword #:val #:accessor r8-val))
(define-method (equal? (a <r8-box>) (b <integer>))
  (eqv? (r8-val a) b))
(define-method (equal? (a <r8-box>) (b <symbol>))
  (eq? (r8-val a) b))

(define bx42 (make <r8-box> #:val 42))
(define r-goops-eq-direct (equal? bx42 42))
(define ht1 (make-vector 1 '()))
(hash-set! ht1 bx42 'found-int)
(hash-set! ht1 (make <r8-box> #:val 'tag) 'found-sym)
(define r-goops-int (hash-ref ht1 42 'miss))
(define r-goops-sym (hash-ref ht1 'tag 'miss))
(define r-goops-rem (pair? (hash-remove! ht1 42)))
(define r-goops-after (hash-ref ht1 42 'gone))

;; 2. Legacy vector hash tables with hash-fold / hash-for-each / hash-map->list / hash-count / hash-clear! / hashx-*
(define vht (make-vector 7 '()))
(hashq-set! vht 'a 10)
(hashq-set! vht 'b 20)
(define r-vec-fold
  (catch #t
    (lambda () (hash-fold (lambda (k v acc) (+ v acc)) 0 vht))
    (lambda (k . a) k)))
(define r-vec-count
  (catch #t
    (lambda () (hash-count (lambda (k v) #t) vht))
    (lambda (k . a) k)))
(define r-vec-map
  (catch #t
    (lambda () (length (hash-map->list cons vht)))
    (lambda (k . a) k)))
(define r-vec-hashx
  (catch #t
    (lambda ()
      (hashx-set! hashq assq vht 'c 30)
      (list (hashx-ref hashq assq vht 'c)
            (pair? (hashx-remove! hashq assq vht 'c))
            (hashx-ref hashq assq vht 'c 'missing)))
    (lambda (k . a) k)))
(define r-vec-clear
  (catch #t
    (lambda ()
      (hash-clear! vht)
      (list (hashq-ref vht 'a 'cleared) (hashq-ref vht 'b 'cleared)))
    (lambda (k . a) k)))

;; 3. destroy-guardian! must not permanently leak already-collected zombies
(define g1 (make-guardian))
(define wv (make-weak-value-hash-table 11))
(define (install-victim)
  (let ((obj (cons 'victim (make-string 16 #\x))))
    (g1 obj)
    (hashq-set! wv 'k obj)
    #t))
(install-victim)
(gc)
(gc)
;; obj is now a zombie in g1 (still pinned by g1->zombies, so still in wv)
(define (check-victim-alive)
  (pair? (hashq-ref wv 'k #f)))
(define r-before-destroy (check-victim-alive))
(destroy-guardian! g1)
(gc)
(gc)
;; After destroy-guardian!, g1 must release its zombies so wv clears 'k!
(define r-after-destroy (hashq-ref wv 'k 'collected))
(define r-destroyed-call
  (catch 'misc-error
    (lambda () (g1))
    (lambda (k . a) k)))

(write
  (list
    (list 'goops-ht r-goops-eq-direct r-goops-int r-goops-sym r-goops-rem r-goops-after)
    (list 'vec-ht r-vec-fold r-vec-count r-vec-map r-vec-hashx r-vec-clear)
    (list 'guardian-destroy r-before-destroy r-after-destroy r-destroyed-call)))
(newline)
