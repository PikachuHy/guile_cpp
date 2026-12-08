;; Regression: SRFI-1 higher-order procedures must validate procedure arguments
;; even on empty/singleton lists, and validate proper lists in `member`, `assoc`,
;; `lset-adjoin`, and `lset-difference!` (reporting their own subr name rather
;; than "car").
(use-modules (srfi srfi-1))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (key . args) key)))

(define (err-key-subr thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (key subr . rest) (list key subr))))

(write (list
  (err-key (lambda () (reduce 123 'id '())))
  (err-key (lambda () (reduce 123 'id '(42))))
  (err-key (lambda () (reduce-right 123 'id '())))
  (err-key (lambda () (reduce-right 123 'id '(42))))
  (err-key (lambda () (filter-map 123 '())))
  (err-key (lambda () (find 123 '())))
  (err-key (lambda () (find-tail 123 '())))
  (err-key (lambda () (take-while 123 '())))
  (err-key (lambda () (drop-while 123 '())))
  (err-key (lambda () (span 123 '())))
  (err-key (lambda () (break 123 '())))
  (err-key (lambda () (remove 123 '())))
  (err-key (lambda () (partition 123 '())))
  (err-key (lambda () (list-tabulate 0 123)))
  (err-key (lambda () (lset-adjoin 123 '(1 2))))
  (err-key (lambda () (delete 'a '() 123)))
  (err-key (lambda () (delete-duplicates '() 123)))
  (err-key (lambda () (member 'z '(a b . c))))
  (err-key (lambda () (assoc 'z '((a . 1) . c))))
  (err-key (lambda () (member 'a '() 123)))
  (err-key (lambda () (assoc 'a '() 123)))
  (err-key-subr (lambda () (lset-adjoin eq? '(1 . 2) 3)))
  (err-key-subr (lambda () (lset-difference! eq? '(1 . 2) '(1))))))
(newline)
