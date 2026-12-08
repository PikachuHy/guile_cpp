(define calls 0)
(define prop
  (primitive-make-property
    (lambda (token key)
      (set! calls (+ calls 1))
      calls)))
(define key (list 'item))
(let* ((first (primitive-property-ref prop key))
       (again (primitive-property-ref prop key)))
  (primitive-property-del! prop key)
  (let ((after-delete (primitive-property-ref prop key)))
    (write (list first again after-delete calls))
    (newline)))
