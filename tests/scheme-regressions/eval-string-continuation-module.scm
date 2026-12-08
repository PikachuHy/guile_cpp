(define target (make-module 31 (list (resolve-interface '(guile)))))
(define resume #f)
(define (save k) (set! resume k))
(module-define! target 'save save)
(module-define! target 'target target)

(define (observe)
  (let ((seen '()))
    (let ((in-target?
           (eval-string "(begin (call/cc save) (eq? (current-module) target))"
                        target)))
      (set! seen (cons in-target? seen)))
    (if resume
        (let ((k resume))
          (set! resume #f)
          (k 'again)))
    (reverse seen)))

(write (observe))
(newline)
