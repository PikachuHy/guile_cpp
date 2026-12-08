(use-modules (srfi srfi-13))

(define (count-with pred text)
  (catch #t
    (lambda () (string-count text pred))
    (lambda (key . args) key)))

;; The predicate must accept one character, including when the range is empty.
(write (list (count-with (lambda () #t) "")
             (count-with (lambda (a b) #t) "a")
             (count-with (lambda (ch) #t) "")))
(newline)
