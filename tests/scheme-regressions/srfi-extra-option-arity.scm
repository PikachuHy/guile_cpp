(use-modules (srfi srfi-1) (srfi srfi-13))

(define (attempt thunk)
  (catch #t thunk (lambda (key . args) key)))

(let ((calls 0))
  (define (compare a b)
    (set! calls (+ calls 1))
    (eq? a b))
  (define (stop? seed)
    (set! calls (+ calls 1))
    #t)
  (define (extra-unfold unfold)
    (attempt (lambda ()
               (unfold stop? (lambda (n) #\x) 1- 0 "a"
                       (lambda (n) "") 'extra))))
  ;; One comparator, or one base and one finalizer, exhausts the optional slots.
  (let* ((mem (attempt (lambda () (member 'a '(a b) compare 'extra))))
         (entry (attempt (lambda () (assoc 'a '((a . 1)) compare 'extra))))
         (left (extra-unfold string-unfold))
         (right (extra-unfold string-unfold-right)))
    (write (list mem entry left right calls)) (newline)))
