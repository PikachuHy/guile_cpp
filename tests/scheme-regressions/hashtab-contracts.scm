;; Review R62: src/hashtab.cpp contracts:
;; 1. hashx-get-handle / hashx-ref / hashx-remove! on empty vector #() return
;;    #f / default / #f (not out-of-range), matching hash-get-handle/ref/remove!
;; 2. hashx-* validate hash (arg 1) and assoc (arg 2) as procedures upfront
;; 3. hashx-create-handle! rejects non-pair truthy assoc return value & rehashes
;; 4. hashq-*/hashv-*/hash-* report exact subr names on bad table arg

(define (err-info thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k subr . rest) (list 'err k subr))))

;; 1. Empty vector #() in hashx-*
(write (list
  (err-info (lambda () (hashx-get-handle hashq assq #() 'k)))
  (err-info (lambda () (hashx-ref hashq assq #() 'k 'dflt)))
  (err-info (lambda () (hashx-remove! hashq assq #() 'k)))
  (err-info (lambda () (hashx-create-handle! hashq assq #() 'k 1)))
  (err-info (lambda () (hashx-set! hashq assq #() 'k 1)))))
(newline)

;; 2. hashx-* upfront procedure validation (even on empty vector #())
(write (list
  (err-info (lambda () (hashx-get-handle 42 assq #() 'k)))
  (err-info (lambda () (hashx-get-handle hashq 42 #() 'k)))
  (err-info (lambda () (hashx-ref 42 assq #() 'k)))
  (err-info (lambda () (hashx-ref hashq 42 #() 'k)))
  (err-info (lambda () (hashx-remove! 42 assq #() 'k)))
  (err-info (lambda () (hashx-remove! hashq 42 #() 'k)))
  (err-info (lambda () (hashx-create-handle! 42 assq (make-hash-table 7) 'k 1)))
  (err-info (lambda () (hashx-create-handle! hashq 42 (make-hash-table 7) 'k 1)))
  (err-info (lambda () (hashx-set! 42 assq (make-hash-table 7) 'k 1)))
  (err-info (lambda () (hashx-set! hashq 42 (make-hash-table 7) 'k 1)))))
(newline)

;; 3. hashx-create-handle! rejects non-pair truthy assoc return value
(let ((ht (make-hash-table 7)))
  (write (list
    (err-info (lambda () (hashx-create-handle! hashq (lambda (k al) 99) ht 'k 1)))
    (err-info (lambda () (hashx-set! hashq (lambda (k al) 99) ht 'k 1))))))
(newline)

;; 4. Exact subr names for hashq-*/hashv-*/hash-* on invalid table
(write (list
  (err-info (lambda () (hashq-get-handle "bad" 'k)))
  (err-info (lambda () (hashq-ref "bad" 'k)))
  (err-info (lambda () (hashq-set! "bad" 'k 1)))
  (err-info (lambda () (hashq-create-handle! "bad" 'k 1)))
  (err-info (lambda () (hashq-remove! "bad" 'k)))
  (err-info (lambda () (hashv-ref "bad" 'k)))
  (err-info (lambda () (hashv-set! "bad" 'k 1)))
  (err-info (lambda () (hashv-remove! "bad" 'k)))
  (err-info (lambda () (hash-ref "bad" 'k)))
  (err-info (lambda () (hash-set! "bad" 'k 1)))
  (err-info (lambda () (hash-remove! "bad" 'k)))))
(newline)
