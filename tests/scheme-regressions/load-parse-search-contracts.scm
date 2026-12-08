;; Review Round 33: src/load.cpp parse-path empty string, search-path validation, primitive-load dir/gc

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. (parse-path "") must return tail (not '("")), and handle multi-segment under GC pressure
(write (list 'parse-path
             (parse-path "")
             (parse-path "" '(tail))
             (parse-path #f '(tail))
             (parse-path "a:b:c:d:e:f:g:h" '(end))))
(newline)

;; 2. search-path must validate path & exts even when filename has '.' or is absolute or path is empty
(write (list 'search-path-validation
             (car (err-info (lambda () (search-path '(".") "foo.scm" 'not-a-list))))
             (car (err-info (lambda () (search-path '(".") "foo.scm" '(123)))))
             (car (err-info (lambda () (search-path '() "foo" '(123)))))
             (car (err-info (lambda () (search-path 'not-a-list "/tmp/foo"))))))
(newline)

;; 3. primitive-load on a directory must fail cleanly with system-error (not silently return unspecified)
(write (list 'primitive-load-dir
             (car (err-info (lambda () (primitive-load "/tmp"))))))
(newline)
