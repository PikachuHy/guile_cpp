;; Regression: pure JIT loop & do-loop mid-execution primitive/global rebind from signal handler,
;; and tail-recursive JIT signal delivery.
(define (spin n) (if (= n -1) 0 (spin (+ n 1))))
(do ((k 0 (+ k 1))) ((= k 25)) (spin -1))
(define r-tail
  (dynamic-wind
    (lambda () (sigaction SIGALRM (lambda (s) (throw 'got-alarm))))
    (lambda ()
      (alarm 1)
      (catch 'got-alarm (lambda () (spin 0)) (lambda args 'caught)))
    (lambda () (alarm 0) (sigaction SIGALRM #f))))

(define do-fired #f)
(define (do-step x) x)
(define (do-loop n)
  (do ((i 0 (+ i (do-step 1)))) ((>= i n) i)))
(do ((k 0 (+ k 1))) ((= k 25)) (do-loop 2))
(define r-do
  (dynamic-wind
    (lambda () (sigaction SIGALRM (lambda (s)
                                    (set! do-fired #t)
                                    (set! do-step (lambda (x) 10000000000)))))
    (lambda ()
      (alarm 1)
      (let ((r (do-loop 5000000000)))
        (list do-fired (> r 5000000000))))
    (lambda () (alarm 0) (sigaction SIGALRM #f))))

(write (list r-tail r-do)) (newline)
