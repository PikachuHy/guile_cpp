;; Review Round 32: src/read.cpp port validation, array spec count, case-insensitive uvec, GC roots

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. read on output port or closed input port must report wrong-type-arg with subr "read"
(let ((out (open-output-string))
      (in (open-input-string "42")))
  (close-input-port in)
  (let ((e1 (err-info (lambda () (read out))))
        (e2 (err-info (lambda () (read in)))))
    (write (list 'read-port-errors
                 (list (car e1) (cadr e1))
                 (list (car e2) (cadr e2))))))
(newline)

;; 2. Array literals with more @lbnd / :len specs than rank must throw read-error
(write (list 'array-excess-specs
             (car (err-info (lambda () (call-with-input-string "#0@1(42)" read))))
             (car (err-info (lambda () (call-with-input-string "#1@1@2(10 20)" read))))
             (car (err-info (lambda () (call-with-input-string "#1:2:3(10 20)" read))))))
(newline)

;; 3. Case-insensitive uniform vector literals (#U8, #S16, #C32)
(let ((saved (read-options)))
  (read-enable 'case-insensitive)
  (let ((r1 (call-with-input-string "#U8(1 2 3)" read))
        (r2 (call-with-input-string "#S16(-5 10)" read))
        (r3 (call-with-input-string "#C32(1.0+2.0i)" read)))
    (read-options saved)
    (write (list 'ci-uvec
                 (u8vector? r1) (u8vector->list r1)
                 (s16vector? r2) (s16vector->list r2)
                 (c32vector? r3) (length (c32vector->list r3))))))
(newline)

;; 4. read_list & array reader survive explicit (gc) triggered by read-hash-extend mid-parse
(read-hash-extend #\~ (lambda (ch port) (gc) 'gc-ok))
(let ((res (call-with-input-string "(a b #~ c d #~ (e #~ f) . #~)" read))
      (arr (call-with-input-string "#2@1:2@3:2((1 #~) (#~ 4))" read)))
  (read-hash-extend #\~ #f)
  (write (list 'read-gc-roots res (array-dimensions arr) (array->list arr))))
(newline)
