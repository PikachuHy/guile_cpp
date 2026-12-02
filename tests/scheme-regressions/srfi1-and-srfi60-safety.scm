;; Regression: SRFI-1 fold GC UAF, selective-import delete-duplicates!/partition! SIGSEGV,
;; SRFI-60 copy-bit non-bool & huge index, rotate-bit-field type & huge width, and list validation.
(use-modules ((srfi srfi-1) #:select (fold delete-duplicates! partition! reduce find delete))
             (srfi srfi-60))
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. SRFI-1 fold must GC-root remaining tails across callback
(define r-fold-gc
  (let ((lst (list (string-copy "AAA") (string-copy "BBB") (string-copy "CCC"))))
    (fold (lambda (x acc)
            (set-cdr! lst '())
            (gc)
            (do ((i 0 (+ i 1))) ((= i 500)) (make-string 3 #\X))
            (cons x acc))
          '() lst)))

;; 2. Selective import delete-duplicates! & partition! must not SIGSEGV
(define r-sel
  (list (delete-duplicates! (list 1 2 1 3 2))
        (call-with-values (lambda () (partition! odd? (list 1 2 3 4))) list)))

;; 3. SRFI-60 copy-bit & rotate-bit-field safety
(define r-srfi60
  (list (err-key (lambda () (copy-bit 0 0 123)))
        (symbol? (err-key (lambda () (copy-bit (ash 1 38) 0 #t))))
        (err-key (lambda () (rotate-bit-field 'not-int 1 0 1)))
        (err-key (lambda () (rotate-bit-field "str" 0 0 8)))))

;; 4. SRFI-1 invalid list/non-list rejection
(define r-srfi1-errs
  (list (symbol? (err-key (lambda () (reduce + 0 '(1 2 . 3)))))
        (symbol? (err-key (lambda () (find odd? 42))))
        (symbol? (err-key (lambda () (delete 1 42))))))

(write (list r-fold-gc r-sel r-srfi60 r-srfi1-errs))
(newline)
