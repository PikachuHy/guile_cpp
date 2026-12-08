;; Campaign 3 Wave 2 (R21-R40) regression:
;; 1. Lexically aliased BuiltinMacro: (let ((m and)) (m #t 42)) & (let ((q quote)) (q hello))
;; 2. EscapeAnalyzer::prescan BSyn::Cond with `quote` test (must box mutated captured local!)
;; 3. EscapeAnalyzer::can_inline_named_let BSyn::Quasiquote (pair unquote & vector `#(,loop))
;; 4. EscapeAnalyzer::can_inline_named_let 1-element cond clause (test) NOT tail position
;; 5. EscapeAnalyzer::can_inline_named_let leading (begin) / (begin (begin ...))
;; 6. Uninitialized letrec via macro / local-eval throws unbound-variable (no SCM_UNDEFINED leak)
;; 7. Local macro in (set! (m) 99) boxes sibling locals
;; 8. Nested quasiquote unquote-splicing ``(a ,@,@x b) & ``#(,@,@x)
;; 9. do result expr & delay reject internal define
;; 10. copy_tree does not share pairs across lexical scopes (memoizing macro isolation)
;; 11. memoize_macro_in_place contains_cell traverses vectors (no self-cycle)
;; 12. SRFI-1 every/any tail-call O(1) stack & find set-cdr! mutation parity
;; 13. resolve_fast_builtin rejects cross-builtin aliasing (< -> =)
;; 14. letrec sym_escapes sees `#(,f) vector escape

(use-modules (srfi srfi-1))

(define (catch-key thunk)
  (catch #t thunk (lambda (k . a) k)))

;; 1. Lexically aliased BuiltinMacro
(define r1
  (list (let ((m and)) (m #t 42))
        (let ((q quote)) (q hello))))

;; 2. prescan BSyn::Cond with first-class syntax `quote` as truthy test
(define r2
  (let ((x 1))
    (let ((g (cond (quote (lambda () x)))))
      (cond (quote (set! x 42)))
      (list (g) x))))

;; 3. can_inline_named_let with quasiquote pair unquote and vector `#(,loop)
(define r3
  (list (let ((x (let loop ((i 0))
                   (if (= i 0) `(quote ,(loop 1)) 'done))))
          x)
        (vector-length (let loop ((n 0)) `#(,loop)))))

;; 4. can_inline_named_let 1-element cond clause (test) must NOT be tail-jumped
(define r4
  (let ((cnt 0))
    (let loop ((n 1))
      (cond
        ((if (= n 0) #f (loop (- n 1))))
        (else (set! cnt (+ cnt 1)) #f)))
    cnt))

;; 5. can_inline_named_let with leading (begin) / (begin (begin 1))
(define r5
  (list (let loop ((i 0)) (begin) (if (< i 3) (loop (+ i 1)) i))
        (let loop ((i 0)) (begin (begin 1)) (if (< i 3) (loop (+ i 1)) i))))

;; 6. letrec uninitialized var via macro / local-eval must NOT leak #<undefined>
(defmacro w2-id (e) e)
(define r6
  (list (catch-key (lambda () (letrec ((x (w2-id y)) (y 1)) x)))
        (catch-key (lambda () (letrec ((x (local-eval 'y (the-environment))) (y 1)) x)))))

;; 7. Local macro in generalized set! boxes sibling local
(define w2-gm (procedure->macro (lambda (e env) 'x)))
(define r7
  (let ((x 1) (m w2-gm))
    (set! (m) 99)
    x))

;; 8. Nested quasiquote unquote-splicing
(define r8
  (let ((x (list 1 2)))
    (list ``(a ,@,@x b)
          ``#(,@,@x))))

;; 9. do result clause & delay reject internal define
(define r9
  (list (catch-key (lambda () (eval '(do () (#t (define x 42) x)) (interaction-environment))))
        (catch-key (lambda () (eval '(force (delay (begin (define x 42) x))) (interaction-environment))))))

;; 10. copy_tree DAG isolation for memoizing macros across lexical scopes
(define-macro (w2-get-val) 'a)
(define r10
  (let ((c '(w2-get-val)))
    (eval `(let ((a 10))
             (list ,c (let ((w2-get-val (lambda () 999))) ,c)))
          (interaction-environment))))

;; 11. memoize_macro_in_place contains_cell skips self-cycle through vectors
(define w2-vec-mac (procedure->memoizing-macro (lambda (e env) `(quote #(,e)))))
(define (w2-vec-fn) (w2-vec-mac 1))
(define r11
  (let ((v (w2-vec-fn)))
    (and (vector? v) (= (vector-length v) 1) (equal? (vector-ref v 0) '(w2-vec-mac 1)))))

;; 12. SRFI-1 every/any tail-call O(1) stack & find set-cdr! mutation parity
(define (w2-walk n)
  (if (= n 0) 'ok (every (lambda (x) (w2-walk (- x 1))) (list n))))
(define r12
  (let ((xs (list 1 2 3)) (n 0))
    (find (lambda (x) (set! n (+ n 1)) (set-cdr! xs '()) #f) xs)
    (list (w2-walk 5000) n)))

;; 13. resolve_fast_builtin rejects cross-builtin aliasing (< -> =)
(define r13
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (module-add! m '< (module-variable (resolve-module '(guile)) '=))
    (eval '(define (f x) (if (< x 10) 'yes 'no)) m)
    (let ((a (eval '(f 5) m)))
      (module-remove! m '<)
      (let ((b (eval '(f 5) m)))
        (list a b)))))

;; 14. letrec sym_escapes sees vector `#(,f) escape
(define r14
  (let ((x 1))
    (letrec ((f (lambda (g) (g))))
      (let ((v `#(,f)))
        (local-eval '(set! f (lambda (g) g)) (procedure-environment (vector-ref v 0)))
        (let ((leaked (f (lambda () 42))))
          (local-eval 'x (procedure-environment leaked)))))))

(write (list r1 r2 r3 r4 r5 r6 r7 r8 r9 r10 r11 r12 r13 r14))
(newline)
