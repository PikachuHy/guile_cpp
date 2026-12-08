(define source-tag
  (procedure->memoizing-macro
   (lambda (form env) (list 'quote (source-property form 'site)))))

(define (tagged-use)
  (let ((form (list 'source-tag)))
    (set-source-property! form 'site 'caller)
    form))

;; The transformer receives the annotated call in either evaluation entry point.
(write (eval (tagged-use) (current-module))) (newline)
(write (primitive-eval (tagged-use))) (newline)
