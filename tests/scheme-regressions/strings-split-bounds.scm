;; Round 12 review regressions (src/strings.cpp & bc_runtime.cpp):
;; 1. string-split accepts char, char-set, and predicate procedure (including inside JIT loops with side effects!)
;; 2. substring / string-copy / string-fill! / substring-move! report exact out-of-range irritant
;; 3. string->list & string-split GC rooting under GC zeal

(define (oor-irritant th)
  (catch (quote out-of-range)
    th
    (lambda (k subr fmt args data) (car data))))

(define (errk th)
  (catch #t th (lambda (k . a) k)))

;; 1. string-split with char-set & procedure
(define sp-cs (errk (lambda () (string-split "a,b;c:d" (char-set #\, #\; #\:)))))
(define sp-pr (errk (lambda () (string-split "a1b22c" char-numeric?))))
(define sp-empty (errk (lambda () (string-split "" char-numeric?))))

;; Side-effecting predicate inside hot JIT loop (must not be treated as pure jit_leaf!)
(define jit-split-calls 0)
(define (hot-split s)
  (let loop ((i 0) (res (quote ())))
    (if (= i 150)
        res
        (loop (+ i 1)
              (string-split s (lambda (c)
                                (set! jit-split-calls (+ jit-split-calls 1))
                                (char=? c #\,)))))))
(define sp-jit (errk (lambda () (hot-split "x,y"))))

;; 2. Exact out-of-range irritants
(define ir-sub-end (oor-irritant (lambda () (substring "abc" 0 99))))
(define ir-sub-ord (oor-irritant (lambda () (substring "abc" 2 1))))
(define ir-copy-end (oor-irritant (lambda () (string-copy "abc" 0 99))))
(define ir-fill-end (oor-irritant (lambda () (string-fill! (string-copy "abc") #\z 0 99))))
(define ir-move-dst (oor-irritant (lambda () (substring-move! "abc" 0 3 (string-copy "xy") 0))))

;; 3. GC rooting stress on string->list and string-split
(define gc-ok
  (and (equal? (string->list "abcdef0123456789")
               (quote (#\a #\b #\c #\d #\e #\f #\0 #\1 #\2 #\3 #\4 #\5 #\6 #\7 #\8 #\9)))
       (equal? (string-split "a,b,c,d,e,f,g,h" #\,)
               (quote ("a" "b" "c" "d" "e" "f" "g" "h")))))

(write
 (list sp-cs sp-pr sp-empty sp-jit jit-split-calls
       ir-sub-end ir-sub-ord ir-copy-end ir-fill-end ir-move-dst
       gc-ok))
(newline)
