;; One leaf supplies two distinct export interfaces to the same evaluation
;; environment. Each interface forwards its own change notification.
(define leaf (make-leaf-environment))
(define left (make-export-environment leaf '(x)))
(define right (make-export-environment leaf '(x)))
(define combined (make-eval-environment left right))
(define notifications 0)
(define observer
  (environment-observe combined
    (lambda (env) (set! notifications (+ notifications 1)))))

(environment-define leaf 'x 'ready)
(write (list (environment-ref combined 'x) notifications)) (newline)
