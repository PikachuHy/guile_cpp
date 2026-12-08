(define (observe)
  (let ((home (current-module)) (target (make-module)))
    (module-define! target 'sample-value 'private)
    (module-define! home 'sample-target target)
    (let* ((explicit
            (catch #t
              (lambda () (eval-string "sample-value" target))
              (lambda (key . args) key)))
           (last-value (eval-string "(set-current-module sample-target) 27"))
           (restored? (eq? (current-module) home)))
      (set-current-module home)
      (list explicit last-value restored?))))

(write (observe)) (newline)
