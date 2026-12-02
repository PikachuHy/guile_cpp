(define (tick) 'ran)
(define registered (system-async tick))
(write (eq? registered tick)) (newline)
(write (catch #t
         (lambda () (registered))
         (lambda (key . args) key))) (newline)
;; A user async and a system async have distinct interfaces in Guile 1.8.
(write (catch #t
         (lambda () (async-mark registered) 'marked)
         (lambda (key . args) key))) (newline)
