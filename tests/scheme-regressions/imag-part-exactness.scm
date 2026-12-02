;; An inexact real has an inexact zero imaginary part in Guile 1.8.
(write (exact? (imag-part 2))) (newline)
(write (exact? (imag-part 2.0))) (newline)
