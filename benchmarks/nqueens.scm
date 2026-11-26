; nqueens -- count solutions of the n-queens puzzle (backtracking + set-free).
(define (safe? row dist placed)
  (if (null? placed)
      #t
      (and (not (= (car placed) row))
           (not (= (abs (- (car placed) row)) dist))
           (safe? row (+ dist 1) (cdr placed)))))

(define (queens n)
  (define (solve k placed)
    (if (= k n)
        1
        (let loop ((i 0) (total 0))
          (if (= i n)
              total
              (loop (+ i 1)
                    (+ total (if (safe? i 1 placed)
                                 (solve (+ k 1) (cons i placed))
                                 0)))))))
  (solve 0 '()))

(display (queens 12)) (newline)
