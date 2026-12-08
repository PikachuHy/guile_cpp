;; Review Round 38: src/read.cpp bare dot, declining #| hook fallback, octal escape > 0377, improper array body

(define (err-key thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k . args) k)))

;; 1. Bare '.' outside dotted-pair position must throw read-error, while #{.}#, ..., .5, (a . b), (. x) work
(write (list 'dot-rules
             (err-key (lambda () (call-with-input-string "." read)))
             (err-key (lambda () (call-with-input-string "(1 . .)" read)))
             (err-key (lambda () (call-with-input-string "'." read)))
             (eq? (call-with-input-string "#{.}#" read) (string->symbol "."))
             (call-with-input-string "(a . b)" read)
             (call-with-input-string "(. 99)" read)
             (call-with-input-string "..." read)
             (call-with-input-string ".5" read)))
(newline)

;; 2. Declining #\| read-hash-extend hook must fall back to built-in nested #| ... |# block comment
(read-hash-extend #\| (lambda (ch port) (if #f #f)))
(let ((r1 (call-with-input-string "#| outer #| inner |# still |# 42" read))
      (r2 (call-with-input-string "(1 #| mid |# 2)" read)))
  (read-hash-extend #\| #f)
  (write (list 'block-comment-fallback r1 r2)))
(newline)

;; 3. String octal escape > 0377 must throw read-error, while \000 and \377 succeed
(write (list 'octal-escapes
             (err-key (lambda () (call-with-input-string "\"\\400\"" read)))
             (err-key (lambda () (call-with-input-string "\"\\777\"" read)))
             (char->integer (string-ref (call-with-input-string "\"\\000\"" read) 0))
             (char->integer (string-ref (call-with-input-string "\"\\377\"" read) 0))))
(newline)

;; 4. Improper list body in #1(1 2 . 3) must throw read-error
(write (list 'improper-array-body
             (err-key (lambda () (call-with-input-string "#1(1 2 . 3)" read)))))
(newline)
