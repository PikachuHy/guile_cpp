;; Round 11 review regressions (src/symbols.cpp):
;; 1. symbol->keyword on uninterned symbols must intern and return eq? keyword matching #:name
;; 2. gensym must return an uninterned symbol that never collides with pre-interned symbols

(define u1 (make-symbol "r11-kw"))
(define u2 (make-symbol "r11-kw"))
(define k1 (symbol->keyword u1))
(define k2 (symbol->keyword u2))
(define k3 #:r11-kw)

(define ht (make-hash-table 31))
(hashq-set! ht k3 (quote hit))

;; Pre-intern "r11g1" before calling gensym
(define pre (string->symbol "r11g1"))
(define g1 (gensym "r11g"))
(define g2 (gensym "r11g"))

;; Stress uninterned symbol->keyword under GC zeal
(define kw-gc-ok
  (let loop ((i 0) (ok #t))
    (if (= i 30)
        ok
        (let* ((nm (string-append "r11-gc-" (number->string i)))
               (ku (symbol->keyword (make-symbol nm)))
               (ki (symbol->keyword (string->symbol nm))))
          (loop (+ i 1) (and ok (eq? ku ki) (symbol-interned? (keyword->symbol ku))))))))

(write
 (list (eq? k1 k2)
       (eq? k1 k3)
       (equal? k1 k3)
       (symbol-interned? (keyword->symbol k1))
       (hashq-ref ht k1)
       (not (symbol-interned? g1))
       (not (eq? g1 pre))
       (not (eq? g1 g2))
       kw-gc-ok))
(newline)
