(use-modules (ice-9 rw))
(define (observe thunk)
  (write (catch #t thunk (lambda (key . args) key))) (newline))

(let ((out (open-output-string)))
  (close-port out)
  ;; A zero-byte request returns immediately. A nonempty request checks OUT.
  (observe (lambda () (write-string/partial "" out)))
  (observe (lambda () (write-string/partial "a" out 1 1)))
  (observe (lambda () (write-string/partial "a" out))))
