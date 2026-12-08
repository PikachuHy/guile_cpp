;; Review R95: `jit_try_compile` sets `m.info.has_side_effect = true` AFTER `run_prepass`
;; has already elided `OP_CHECK_MACRO` (because `m.info.has_side_effect` was still false
;; during `run_prepass`). In side-effecting / `force_osr` mode, `OP_TAIL_CALL` (Indirect)
;; OSR-deopts AT `OP_TAIL_CALL` (past the skipped `OP_CHECK_MACRO`), so calling a
;; first-class macro (`procedure->macro` / `procedure->syntax`) skips macro expansion
;; and throws `wrong-type-arg` instead of expanding the macro!

(define *sink* (vector 0))

;; Returns the unevaluated argument syntax (symbol 'x), never evaluating it!
(define my-syn
  (procedure->syntax
   (lambda (form env)
     (cadr form))))

;; Case 1: Pure helper `apply-op` compiled with `force_osr=true` because a
;; side-effecting caller tail-calls it indirectly!
(define (apply-op f x)
  (f x))

(define (se-tail-driver cb f x)
  (vector-set! *sink* 0 x)
  (cb f x))

(define (id-fn x) x)

(let lp ((i 0))
  (if (< i 50)
      (begin
        (apply-op id-fn i)
        (se-tail-driver apply-op id-fn i)
        (lp (+ i 1)))))

(define r1 (catch #t (lambda () (apply-op my-syn 23)) (lambda (k . a) k)))
(define r2 (catch #t (lambda () (se-tail-driver apply-op my-syn 45)) (lambda (k . a) k)))

;; Case 2: Pure sibling closure inside a side-effecting cluster (`cluster_has_side_effect=true`
;; propagated AFTER `run_prepass` of the pure child closure!).
(define (make-pair-fns)
  (letrec ((se-entry (lambda (f x)
                       (vector-set! *sink* 0 x)
                       (pure-child f x)))
           (pure-child (lambda (f x)
                         (f x))))
    (cons se-entry pure-child)))

(define pf (make-pair-fns))
(define se-entry (car pf))
(define pure-child (cdr pf))

(let lp ((i 0))
  (if (< i 50)
      (begin
        (se-entry id-fn i)
        (lp (+ i 1)))))

(define r3 (catch #t (lambda () (se-entry my-syn 7)) (lambda (k . a) k)))
(define r4 (catch #t (lambda () (pure-child my-syn 9)) (lambda (k . a) k)))

(write (list r1 r2 r3 r4))
(newline)
