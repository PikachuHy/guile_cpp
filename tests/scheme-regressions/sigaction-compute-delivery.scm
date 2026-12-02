(define received 0)
(define (handler signo) (set! received (+ received 1)))

(dynamic-wind
  (lambda () (sigaction SIGUSR1 handler))
  (lambda ()
    (kill (getpid) SIGUSR1)
    ;; Allow up to half a second of Scheme computation for delivery.
    (let ((deadline (+ (get-internal-real-time)
                       (quotient internal-time-units-per-second 2))))
      (let spin ()
        (if (and (zero? received) (< (get-internal-real-time) deadline))
            (begin
              (do ((i 0 (+ i 1))) ((= i 1000)))
              (spin)))))
    (write received) (newline)
    (select '() '() '() 0)
    (write received) (newline))
  (lambda () (sigaction SIGUSR1 #f)))
