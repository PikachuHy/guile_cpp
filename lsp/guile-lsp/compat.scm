;; ============================================================================
;; guile-lsp/compat.scm — Cross-version Guile 1.8 / 2.x / 3.x compatibility
;; ============================================================================

(define-module (guile-lsp compat))

;; Guile 2.x / 3.x already provide hygienic core `when` and `unless` in (guile).
;; Only define and export fallback macros on Guile 1.8 / guile_cpp where they
;; are absent, avoiding duplicate-binding warnings and core syntax shadowing.
(if (not (defined? 'when))
    (begin
      (define-macro (when test . body)
        (if (null? body)
            `(if ,test (if #f #f))
            `(if ,test (let () ,@body))))
      (export when)))

(if (not (defined? 'unless))
    (begin
      (define-macro (unless test . body)
        (if (null? body)
            `(if (not ,test) (if #f #f))
            `(if (not ,test) (let () ,@body))))
      (export unless)))
