; tak -- Gabriel benchmark: recursive call overhead.
; Sized so that Chez needs well over its ~40 ms startup to finish: below that,
; the vs-chez ratio is measuring exit latency, not the program.
(define (tak x y z)
  (if (not (< y x))
      z
      (tak (tak (- x 1) y z)
           (tak (- y 1) z x)
           (tak (- z 1) x y))))
(display (tak 30 21 10)) (newline)
