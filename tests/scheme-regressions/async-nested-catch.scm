(define result 'pending)
(define (inner) (throw 'nested))
(define (outer)
  (set! result
        (catch 'nested
          (lambda ()
            (system-async-mark inner)
            (select '() '() '() 0)
            'returned)
          (lambda args 'caught-inside))))

;; The nested callback has a delivery point inside outer's catch.
(write (catch 'nested
         (lambda ()
           (system-async-mark outer)
           (select '() '() '() 0)
           result)
         (lambda args 'escaped)))
(newline)
