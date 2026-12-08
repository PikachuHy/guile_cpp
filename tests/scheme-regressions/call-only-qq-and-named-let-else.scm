;; R83: EscapeAnalyzer::is_param_call_only soundness (structurally matched
;; unquote/unquote-splicing in quasiquote regardless of lexical shadowing,
;; and user macros) + check_loop_expr named-let `else`/`=>` shadowing.

(define (catch-val thunk)
  (catch #t
    thunk
    (lambda (key . args) key)))

;; 1. Shadowed `unquote` inside quasiquote must STILL be recognized structurally
;; by `is_param_call_only`, so `k` is not falsely marked call-only and retains
;; its full enclosing `procedure-environment` (`outer-val` = 777).
(define (make-shadowed-unquote-escape outer-val)
  (letrec ((f (lambda (k flag)
                (if flag
                    (k 0)
                    (f (lambda (unquote) (car (quasiquote ((unquote k))))) #t)))))
    (f (lambda () 42) #f)))

(define esc1 (make-shadowed-unquote-escape 777))
(write (catch-val
        (lambda ()
          (local-eval 'outer-val (procedure-environment esc1)))))
(newline)

;; 2. Same with `unquote-splicing` shadowed lexically inside quasiquote.
(define (make-shadowed-splice-escape outer-val)
  (letrec ((f (lambda (k flag)
                (if flag
                    (k 0)
                    (f (lambda (unquote-splicing)
                         (car (quasiquote ((unquote-splicing (list k))))))
                       #t)))))
    (f (lambda () 43) #f)))

(define esc2 (make-shadowed-splice-escape 888))
(write (catch-val
        (lambda ()
          (local-eval 'outer-val (procedure-environment esc2)))))
(newline)

;; 3. Named-let named `else` with `(cond (else ...))` must NOT fail to compile;
;; `else` is lexically bound to the loop procedure (truthy), so the clause runs.
(write (let else ((n 1))
         (cond (else (if (= n 0) 'done (else (- n 1)))))))
(newline)

;; 4. Named-let named `else` where `(cond (else ...))` returns directly.
(write (let else ((n 1))
         (cond (else 'ok))))
(newline)

;; 5. Named-let named `=>` with `(cond (#t => ...))` must evaluate `=>` as variable.
(write (let => ((n 1))
         (if (= n 0)
             'arrow-done
             (cond (#t => (=> (- n 1)))))))
(newline)

;; 6. Named-let inside scope with globally bound `else`.
(define else #f)
(write (let loop ((n 2))
         (if (= n 0)
             'global-else-ok
             (cond (else 'wrong)
                   (#t (loop (- n 1)))))))
(newline)
