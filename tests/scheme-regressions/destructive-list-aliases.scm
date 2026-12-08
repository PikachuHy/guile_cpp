(let* ((left (list 1 3)) (right (list 2 4))
       (result (merge! left right <)))
  ;; Aliases to the original input lists observe the relinked cells.
  (write (list result (eq? result left) (eq? (cdr result) right) left right))
  (newline))

;; Observe both the returned ordering and an alias to the original first cell.
(let* ((original (list 3 1 2))
       (sorted (sort! original <)))
  (write (list sorted (eq? original (cddr sorted)) original))
  (newline))
