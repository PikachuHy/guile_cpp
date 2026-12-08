;; Regression: EscapeAnalyzer must not assume a `letrec` binding's call-only mask
;; remains invariant when a sibling closure exposes that binding to mutation via
;; `procedure-environment` + `local-eval`.

(define (make-pair-fns)
  (letrec ((f (lambda (k) (k))))
    (let ((sib (lambda () f))
          (inner (lambda (secret y)
                   (f (lambda () y)))))
      (list sib inner))))

;; Warm up so make-pair-fns, f, sib, and inner compile to bytecode
(make-pair-fns)

(let* ((pair-fns (make-pair-fns))
       (sib (car pair-fns))
       (inner (cadr pair-fns)))
  ;; Rebind `f` in the shared lexical environment so `k` escapes!
  (local-eval '(set! f (lambda (k) k)) (procedure-environment sib))
  ;; Call inner twice so `inner` and the escaped lambda also run compiled
  (inner 'warm 'warm)
  (let ((escaped (inner 'hidden-binding 'orig-y)))
    (escaped)
    (escaped)
    (let ((sec (catch #t
                 (lambda () (local-eval 'secret (procedure-environment escaped)))
                 (lambda (k . a) k))))
      (catch #t
        (lambda () (local-eval '(set! y 'updated-y) (procedure-environment escaped)))
        (lambda (k . a) k))
      (write (list sec (escaped)))
      (newline))))
