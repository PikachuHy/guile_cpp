(define p (open-output-string))
(display "ab" p)
(write (seek p 4 SEEK_SET)) (newline)
;; The extended string, including padding, is visible before the next write.
(write (map char->integer (string->list (get-output-string p)))) (newline)
(write (seek p 0 SEEK_END)) (newline)
(close-port p)
