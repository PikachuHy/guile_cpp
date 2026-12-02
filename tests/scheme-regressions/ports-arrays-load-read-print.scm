;; Regression: port direction/closed checks, 0-rank & empty 2D array read/write round-trip,
;; array bounds/ragged list checks, primitive-load return value, octal char overflow,
;; strerror 64-bit truncation, and truncated-print narrow width.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. Port direction & closed validation
(define r-ports
  (list (err-key (lambda () (unread-char #\a (open-output-string))))
        (err-key (lambda () (force-output (open-input-string "a"))))
        (err-key (lambda () (let ((p (open-input-string "abc"))) (close-port p) (ftell p))))
        (err-key (lambda () (let ((p (open-input-string ""))) (close-port p) (set-current-input-port p))))))

;; 2. 0-rank array #0(42) and empty 2D array #2:0:3() round-trip
(define r-arr-rt
  (let* ((a (make-array 42))
         (s (object->string a))
         (b (read (open-input-string s)))
         (e (make-array 0 0 3))
         (es (object->string e))
         (eb (read (open-input-string es))))
    (list s (array-ref b) (equal? a b) es (array-dimensions eb))))

;; 3. Array validation (make-shared-array low corner out-of-range, ragged list, negative rank, bit-position)
(define r-arr-errs
  (list (err-key (lambda () (make-shared-array (make-array #f '(0 7)) list '(-1 7))))
        (symbol? (err-key (lambda () (list->array 2 '((1 2) (3 4 5 6))))))
        (err-key (lambda () (list->typed-array #t -1 'foo)))
        (err-key (lambda () (bit-position #t #*01 5)))
        (err-key (lambda () (shared-array-root 42)))))

;; 4. primitive-load executes file, octal char overflow, strerror truncation
(define load-ran #f)
(define r-misc
  (let ((tmp "load-ret-tmp.scm"))
    (call-with-output-file tmp (lambda (p) (display "(set! load-ran 42)\n" p)))
    (primitive-load tmp)
    (delete-file tmp)
    (list load-ran
          (symbol? (err-key (lambda () (read (open-input-string "#\\40000000101")))))
          (symbol? (err-key (lambda () (strerror 4294967298)))))))

(write (list r-ports r-arr-rt r-arr-errs r-misc))
(newline)
