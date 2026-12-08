;; GNU Guile 1.8 preserves ordinary backslashes inside #{...}# names.
(define (same-name? prefix n)
  (let* ((name (string-append "a" (make-string n #\\) "b"))
         (datum (call-with-input-string (string-append prefix name "}#") read))
         (symbol (if (keyword? datum) (keyword->symbol datum) datum)))
    (string=? name (symbol->string symbol))))

(write (map (lambda (n) (list (same-name? "#{" n) (same-name? "#:#{" n)))
            '(0 1 2)))
(newline)
