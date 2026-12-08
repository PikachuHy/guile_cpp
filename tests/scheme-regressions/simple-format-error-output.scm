(let* ((out (open-output-string))
       (result (catch #t
                 (lambda () (simple-format out "first~%pending~x") 'accepted)
                 (lambda (key . args) key))))
  ;; The completed newline directive has committed the first line to OUT.
  (write (list result (get-output-string out)))
  (newline)
  (close-port out))
