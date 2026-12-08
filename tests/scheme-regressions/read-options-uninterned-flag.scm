;; An uninterned symbol with the same spelling does not name the option.
(let* ((flag (make-symbol "case-insensitive"))
       (status (catch #t
                 (lambda () (read-options (list flag)) 'accepted)
                 (lambda (key . args) key))))
  (write (list (eq? flag 'case-insensitive) status
               (symbol->string (call-with-input-string "MixedCase" read))))
  (newline))
