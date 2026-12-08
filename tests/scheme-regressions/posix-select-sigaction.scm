;; R48: posix.cpp select negative fd, #f secs + usecs, post-select signal mutation & sigaction rooting

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f))
    (lambda (key . args)
      (list 'err key (and (pair? args) (car args))))))

;; 1. Negative fd in select must fail (not silently return empty sets)
(write
 (list 'select-neg-fd
       (catch-err (lambda () (select '(-1) '() '() 0)))
       (catch-err (lambda () (select '() '(-5) '() 0)))
       (catch-err (lambda () (select '() '() #(-2) 0)))))
(newline)

;; 2. select with secs = #f and usecs supplied must throw wrong-type-arg (not silently ignore usecs)
(write
 (list 'select-false-secs-usecs
       (catch-err (lambda () (select '() '() '() #f 100)))
       (catch-err (lambda () (select '() '() '() #f 'bad)))))
(newline)

;; 3. Normal select on ready pipe (list & vector) + sigaction query/set GC stress
(let* ((p (pipe))
       (r (car p))
       (w (cdr p)))
  (display "x" w)
  (force-output w)
  (let ((res-l (select (list r) '() '() 0))
        (res-v (select (vector r) #() #() 0 0)))
    (write (list 'select-ready
                 (and (equal? (car res-l) (list r))
                      (null? (cadr res-l))
                      (null? (caddr res-l)))
                 (and (equal? (car res-v) (vector r))
                      (equal? (cadr res-v) #())
                      (equal? (caddr res-v) #()))))
    (newline))
  (close-port r)
  (close-port w))

;; 4. sigaction query/set GC stress
(let ((h (lambda (s) s)))
  (let loop ((i 0) (ok #t))
    (if (= i 20)
        (begin
          (sigaction SIGUSR1 #f)
          (write (list 'sigaction-gc ok))
          (newline))
        (let ((prev (sigaction SIGUSR1 h)))
          (let ((cur (sigaction SIGUSR1)))
            (loop (+ i 1) (and ok (pair? prev) (eq? (car cur) h))))))))
