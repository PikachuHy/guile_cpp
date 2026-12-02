(define replay #f)
(define events '())
(let ((item `(before ,(call-with-current-continuation
                         (lambda (k) (set! replay k) 1)) after)))
  (set! events (cons item events))
  (if (= (length events) 1) (replay 2) #f))
(write (reverse events)) (newline)

