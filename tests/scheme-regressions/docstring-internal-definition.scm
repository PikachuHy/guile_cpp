(use-modules (srfi srfi-35))

(define (twice n)
  "Return twice N."
  (define (double x) (+ x x))
  (double n))
(write (catch #t (lambda () (twice 6)) (lambda (key . args) key))) (newline)
(write (procedure-documentation twice)) (newline)

;; extract-condition uses the same documented internal-definition pattern.
(define record-type (make-condition-type 'example &condition '(field)))
(define value (make-condition record-type 'field 7))
(write (catch #t
         (lambda () (condition-ref (extract-condition value record-type) 'field))
         (lambda (key . args) key))) (newline)
