;; Regression: first-class continuations are bound to their creating thread in
;; GNU Guile 1.8.8 ("continuation called from wrong thread" => `misc-error`).
;; A child thread must not jump into a parent thread's continuation (nor unwind
;; the parent thread's dynamic-wind guards), and vice versa.

(define parent-k #f)
(define child-k #f)
(define log '())

(let ((v (call/cc (lambda (k) (set! parent-k k) 'init))))
  (if (eq? v 'init)
      (begin
        (dynamic-wind
          (lambda () (set! log (cons 'parent-in log)))
          (lambda ()
            (let ((th (call-with-new-thread
                       (lambda ()
                         (call/cc (lambda (ck) (set! child-k ck)))
                         (catch #t
                           (lambda () (parent-k 'escaped-from-child) 'no-error)
                           (lambda (key . args) key))))))
              (set! log (cons (join-thread th) log))))
          (lambda () (set! log (cons 'parent-out log))))
        (let ((rev-err (catch #t
                         (lambda () (child-k 'from-parent) 'no-error)
                         (lambda (key . args) key))))
          (set! log (cons rev-err log))))
      (set! log (cons v log))))

(write (reverse log))
(newline)
