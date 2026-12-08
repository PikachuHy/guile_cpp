(define (try proc n d)
  (catch 'wrong-type-arg
    (lambda () (proc n d))
    (lambda (key . args) key)))
(define procedures (list quotient remainder modulo gcd lcm))
(write (map (lambda (proc) (try proc 6 4)) procedures)) (newline)
(write (map (lambda (proc) (try proc 6.0 4)) procedures)) (newline)
(write (map (lambda (proc) (try proc 6 4.0)) procedures)) (newline)
