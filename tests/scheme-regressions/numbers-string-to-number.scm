;; R52: string->number radix > 18 ('i'/'I' digits) & #e huge exponent parsing

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (key . args) (list 'err key))))

;; 1. In radix > 18, 'i' and 'I' are valid digits (value 18), NOT complex unit!
(write
 (list 'radix-gt-18
       (string->number "1i" 20)
       (string->number "1I" 20)
       (string->number "hi" 36)
       (string->number "+i" 20)
       (string->number "-i" 36)
       (string->number "2/1i" 20)
       (string->number (number->string 38 20) 20)
       (string->number (number->string -630 36) 36)
       ;; Base 16 and 10 complex numbers must remain unaffected
       (string->number "+i" 10)
       (string->number "-i" 16)
       (string->number "1+2i" 16)))
(newline)

;; 2. #e decimal with huge exponent: zero mantissa => exact 0, non-zero => out-of-range
(write
 (list 'exact-huge-exp
       (catch-err (lambda () (string->number "#e0e999999999999999999999999999")))
       (catch-err (lambda () (string->number "#e0.0e-999999999999999999999999999")))
       (catch-err (lambda () (string->number "#e1e999999999999999999999999999")))
       (catch-err (lambda () (string->number "#e1e-999999999999999999999999999")))))
(newline)
