;; Squaring time must scale smoothly across the FFT -> 3-prime NTT switch.
;; 7.3M-bit -> 8.4M-bit operands currently jump from ~9 ms to ~570 ms
;; (GNU 1.8.8 / GMP: 15 ms -> 20 ms).
(define (now) (let ((t (gettimeofday))) (+ (car t) (/ (cdr t) 1000000.))))
(define (tsq bits)
  (let ((x (- (ash 1 bits) 12345)))
    (* x x)
    (let ((t0 (now))) (* x x) (* x x) (- (now) t0))))
(define small (tsq 7340032))
(define big (tsq 8388608))
(write (< big (* 4 (max small 0.002)))) (newline)
