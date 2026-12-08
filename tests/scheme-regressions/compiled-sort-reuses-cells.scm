(define (sort-case proc)
  (let* ((xs (list 3 1 2))
         (cells (list xs (cdr xs) (cddr xs)))
         (sorted (proc xs <)))
    ;; Check identity independently of the order in which the cells were linked.
    (list sorted
          (map (lambda (cell) (if (memq cell cells) #t #f))
               (list sorted (cdr sorted) (cddr sorted))))))
(write (sort-case sort!)) (newline)
(write (sort-case sort!)) (newline)
(write (sort-case stable-sort!)) (newline)
