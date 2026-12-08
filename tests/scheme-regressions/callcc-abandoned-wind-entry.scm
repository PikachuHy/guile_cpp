(define resume #f)
(define events '())
(define active? #f)
(define entries 0)

(let ((v (call/cc (lambda (k) (set! resume k) 'first))))
  (set! events (cons v events)))

;; Jump out of this extent. Its before thunk must run only once.
(dynamic-wind
  (lambda () (set! entries (+ entries 1)) (set! active? #t))
  (lambda () (resume 'second))
  (lambda () (set! active? #f)))

(write (list (reverse events) entries active?)) (newline)
