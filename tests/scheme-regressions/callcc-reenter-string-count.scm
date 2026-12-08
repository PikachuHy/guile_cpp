(use-modules (srfi srfi-13))

(define (count-again)
  (let ((saved #f) (history '()) (first? #t))
    (let ((n (string-count "ab"
               (lambda (ch)
                 (if (char=? ch #\a)
                     (call/cc (lambda (k) (set! saved k) #t))
                     #t)))))
      (set! history (cons n history))
      ;; Exclude the first character on the second traversal.
      (if first?
          (begin (set! first? #f) (saved #f))
          (reverse history)))))

(write (count-again)) (newline)
(write (count-again)) (newline)
