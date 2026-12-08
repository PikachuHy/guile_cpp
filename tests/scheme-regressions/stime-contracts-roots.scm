;; Review Round 41: src/stime.cpp arg pos, 32-bit int truncation, NUL guards, GC roots & barriers

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr margs data))))

;; 1. strftime must report position 2 when tm vector (arg 2) has wrong type
(let ((e (err-info (lambda () (strftime "%Y" 'not-a-tm)))))
  (write (list 'strftime-pos (car e) (cadr e) (car (caddr e)))))
(newline)

;; 2. vector_to_tm must reject 2^32 truncation in tm fields (instead of silently becoming 0)
(let ((tm (gmtime 0)))
  (set-tm:sec tm (expt 2 32))
  (let ((e1 (car (err-info (lambda () (strftime "%S" tm)))))
        (e2 (car (err-info (lambda () (mktime tm))))))
    (write (list 'tm-int-trunc e1 e2))))
(newline)

;; 3. NUL bytes in TZ, strftime format, and strptime format/string must throw misc-error
(let ((tm (gmtime 0))
      (nul-s (string #\a #\nul #\b)))
  (write (list 'stime-nul
               (car (err-info (lambda () (localtime 0 nul-s))))
               (car (err-info (lambda () (strftime nul-s tm))))
               (car (err-info (lambda () (strptime nul-s "2020"))))
               (car (err-info (lambda () (strptime "%Y" nul-s)))))))
(newline)

;; 4. tm_to_vector / mktime / strptime / times / gettimeofday under GC pressure
(let* ((gt (gmtime 0))
       (lt (localtime 0 "UTC"))
       (mk (mktime gt "UTC"))
       (sp (strptime "%Y-%m-%d" "2020-05-15"))
       (ts (times))
       (tod (gettimeofday)))
  (write (list 'stime-gc-ok
               (vector? gt) (vector-ref gt 10)
               (vector? lt)
               (pair? mk) (= (car mk) 0)
               (pair? sp) (= (cdr sp) 10)
               (vector? ts) (= (vector-length ts) 5)
               (pair? tod))))
(newline)
