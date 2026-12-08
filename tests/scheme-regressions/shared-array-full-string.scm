(let* ((source (string-copy "cat"))
       (all (make-shared-array source list (string-length source)))
       (part (make-shared-array source list 2))
       (edited (catch #t
                 (lambda () (string-set! all 0 #\b) 'updated)
                 (lambda (key . args) key))))
  (write (list (string? all) (eq? all source) edited source (array-ref part 0)))
  (newline))
