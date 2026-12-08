;; Reproduces: `equal?`/`hash` & `eqv?`/`hashv` contract violations, false `equal?`
;;             past depth 1000, `module-import-interface` local lookup, GOOPS
;;             primitive-generic `eqv?` on built-ins, and cyclic environment SIGSEGV
;;             (src/eq.cpp:79, 90, 194; src/hashtab.cpp:51-76, 94-117, 211;
;;              src/modules.cpp:454; src/environments.cpp:51, 118)

(use-modules (oop goops))

;; 1. Hash-table contract: if (equal? a b), then (= (hash a N) (hash b N)) and hash-ref finds b
(define complex-hash-ok
  (let ((z1 (make-rectangular 0.0 1.0))
        (z2 (make-rectangular -0.0 1.0))
        (ht (make-hash-table)))
    (hash-set! ht z1 'ok)
    (or (not (equal? z1 z2))
        (and (= (hash z1 1000) (hash z2 1000))
             (eq? (hash-ref ht z2) 'ok)))))

;; 2. Hashv contract on NaNs with differing sign bits
(define nan-hashv-ok
  (let ((n1 +nan.0)
        (n2 (- +nan.0))
        (ht (make-hash-table)))
    (hashv-set! ht n1 'ok)
    (or (not (eqv? n1 n2))
        (and (= (hashv n1 1000) (hashv n2 1000))
             (eq? (hashv-ref ht n2) 'ok)))))

;; 3. Hash-table contract on VectorObj vs 1D shared ArrayObj
(define shared-vec-hash-ok
  (let ((v #(1 2 3))
        (a (make-shared-array #(0 1 2 3) (lambda (i) (list (+ i 1))) 3))
        (ht (make-hash-table)))
    (hash-set! ht v 'ok)
    (or (not (equal? v a))
        (and (= (hash v 1000) (hash a 1000))
             (eq? (hash-ref ht a) 'ok)))))

;; 4. Finite non-cyclic lists deeper than 1000 with distinct leaves must NOT compare equal?
(define deep-distinct-ok
  (letrec ((nest (lambda (n leaf)
                   (if (= n 0) leaf (list (nest (- n 1) leaf))))))
    (not (equal? (nest 1005 'alpha) (nest 1005 'beta)))))

;; 5. GOOPS primitive-generic eqv? specialized on built-in <string>
(define-method (eqv? (a <string>) (b <string>)) (string=? a b))
(define prim-generic-eqv-ok (eqv? (string #\a) (string #\a)))

;; 6. Cyclic first-class environment must raise catchable error (or handle cycle), NOT SIGSEGV!
(define cyclic-env-no-crash
  (catch #t
    (lambda ()
      (let ((e (make-export-environment (make-leaf-environment) '(a))))
        (export-environment-set-private! e e)
        (export-environment-set-private! e e)
        #t))
    (lambda (k . a) #t)))

(write (list complex-hash-ok
             nan-hashv-ok
             shared-vec-hash-ok
             deep-distinct-ok
             prim-generic-eqv-ok
             cyclic-env-no-crash))
(newline)
