;; Review R98: `OP_MAKE_VEC` omitted `emit_rebound_guard(false, add_deopt_stub(pc, sd))`
;; and `clear_bb_guards()`, and `SLOW_MAKE_VEC` only checked `!v.fast_core_ok` (ignoring
;; `ctx->core_rebound` from module shadowing) and invoked rebound `make-vector` directly
;; via C++ `v.apply` instead of OSR-deopting.
;; 1. Shadowing `make-vector` in the current module mid-function (leaving `fast_core_ok=#t`)
;;    was completely ignored by `OP_MAKE_VEC` / `SLOW_MAKE_VEC`!
;; 2. Rebinding `make-vector` to a procedure that rebinds `+` mid-basic-block left
;;    `bb_arith_checked = true`, so the next `(+ x 1)` in the same BB ran stale `+`!
;; 3. Rebinding `make-vector` to a procedure that calls `(make-stack #t)` or `(call/cc ...)`
;;    lost the enclosing JIT caller frame!

(define *saved-k* #f)
(define *seen-stack* #f)

(define (stack-has-name? st target)
  (let ((n (stack-length st)))
    (let lp ((i 0))
      (if (>= i n)
          #f
          (let* ((fr (stack-ref st i))
                 (pr (frame-procedure fr)))
            (if (and (procedure? pr) (eq? (procedure-name pr) target))
                #t
                (lp (+ i 1))))))))

;; Case 1: Mid-function module shadowing of `make-vector` via `hashq-set!` on obarray
;;         (stays in JIT! sets `ctx->core_rebound = 1` while `v.fast_core_ok` remains `#t`!)
(define m98 (make-module 31 (list (resolve-interface '(guile)))))
(define m98-ob (module-obarray m98))
(define m98-shadow-var (make-variable (lambda args (cons 'shadowed-mv args))))
(eval
 `(begin
    (define (r98-shadow-caller trigger?)
      (if trigger?
          (hashq-set! ',m98-ob 'make-vector ',m98-shadow-var))
      (make-vector 2 7)))
 m98)

(define r98-shadow-caller (module-ref m98 'r98-shadow-caller))
(let lp ((i 0))
  (if (< i 200)
      (begin (r98-shadow-caller #f) (lp (+ i 1)))))

(define c1 (r98-shadow-caller #t))

;; Case 2: Rebound `make-vector` that mutates `+` in the same basic block after `(+ x 1)`
;;         AND checks `(make-stack #t)` + `(call/cc ...)`!
(define orig-make-vector make-vector)
(define orig-plus +)

(define (rebind-mv-to-plus-mutator!)
  (set! make-vector
        (lambda (k fill)
          (set! *seen-stack* (make-stack #t))
          (set! + (lambda (a b) 999))
          (orig-make-vector k fill))))

(define (r98-bb-guard-caller x trigger?)
  (if trigger? (rebind-mv-to-plus-mutator!))
  ;; Same basic block: first (+ x 1) sets bb_arith_checked = true;
  ;; then (make-vector 2 0) triggers rebound make-vector which rebinds +;
  ;; then second (+ x 1) MUST see the new + (returning 999, NOT (+ x 1))!
  (let* ((a (+ x 1))
         (v (make-vector 2 0))
         (b (+ x 1)))
    (list a (vector-length v) b)))

(let lp ((i 0))
  (if (< i 200)
      (begin (r98-bb-guard-caller i #f) (lp (+ i 1)))))

(set! *seen-stack* #f)
(define c2 (r98-bb-guard-caller 10 #t))

;; Restore globals BEFORE running stack-has-name? (which uses `+`!)
(set! + orig-plus)
(set! make-vector orig-make-vector)

(define c2-stack (and *seen-stack* (stack-has-name? *seen-stack* 'r98-bb-guard-caller)))

;; Case 3: Rebound `make-vector` invoking `call/cc` inside JIT caller
(define (rebind-mv-to-cc!)
  (set! make-vector
        (lambda (k fill)
          (call-with-current-continuation
           (lambda (cont)
             (set! *saved-k* cont)
             (orig-make-vector k fill))))))

(define (r98-cc-caller trigger?)
  (if trigger? (rebind-mv-to-cc!))
  (let ((v (make-vector 2 5)))
    (list 'after-mv v)))

(let lp ((i 0))
  (if (< i 200)
      (begin (r98-cc-caller #f) (lp (+ i 1)))))

(define c3-results '())
(let ((runs 0))
  (let ((res (r98-cc-caller #t)))
    (set! runs (+ runs 1))
    (set! c3-results (cons res c3-results))
    (if (= runs 1)
        (*saved-k* 'reentered))))

(set! make-vector orig-make-vector)

(write (list c1 c2 c2-stack c3-results))
(newline)
