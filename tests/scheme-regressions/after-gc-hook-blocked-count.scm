(define calls 0)
(define (count-gc) (set! calls (+ calls 1)))
(gc)
(add-hook! after-gc-hook count-gc)
(call-with-blocked-asyncs
 (lambda ()
   (gc)
   (gc)))
(remove-hook! after-gc-hook count-gc)
;; Both collections have finished and the asynchronous block has ended.
(write calls) (newline)
