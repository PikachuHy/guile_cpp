;; At this scale 10^-12 is thousands of double-precision steps.
(let* ((x 0.5)
       (y (- x 0.000000000001))
       (x-text (number->string x 3))
       (y-text (number->string y 3)))
  (write (list (< y x) (string=? x-text y-text)))
  (newline))
