;; R42: regex.cpp & main.cpp contracts and rooting

(use-modules (ice-9 popen) (ice-9 rdelim))

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f #f))
    (lambda (key . args)
      (list 'err key
            (and (pair? args) (car args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (caddr args))))))

;; 1. make-regexp flag truncation (> INT_MAX) and exact argument position for 3rd+ arg
(write
 (list 'make-regexp-flags
       (let ((r (catch-err (lambda () (make-regexp "a" (expt 2 32))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (make-regexp "a" (- (expt 2 32)))))))
         (list (car r) (cadr r) (caddr r)))
       (let ((r (catch-err (lambda () (make-regexp "a" regexp/icase 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (make-regexp (string #\a #\nul #\b) regexp/icase)))))
         (list (car r) (cadr r) (caddr r)))))
(newline)

;; 2. regexp-exec eflags truncation (> INT_MAX) & large match vector GC stress
(write
 (list 'regexp-exec-flags
       (let* ((rx (make-regexp "(a)(b)(c)(d)"))
              (r1 (catch-err (lambda () (regexp-exec rx "abcd" 0 (expt 2 32)))))
              (r2 (catch-err (lambda () (regexp-exec rx "abcd" 0 (- (expt 2 32)))))))
         (list (list (car r1) (cadr r1) (caddr r1))
               (list (car r2) (cadr r2) (caddr r2))
               (let ((m (regexp-exec rx "xxabcdyy" 2)))
                 (list (vector-length m) (vector-ref m 1) (vector-ref m 5)))))))
(newline)

;; 3. CLI option validation & -e without script file
(define guile-bin
  (or (getenv "GUILE_REGRESSION_BIN")
      (string-append (dirname (dirname (dirname (car (command-line)))))
                     "/build/guile")))

(define (run-cli cmd-tail)
  (let* ((p (open-input-pipe (string-append "\"" guile-bin "\" " cmd-tail " </dev/null 2>/dev/null")))
         (out (read-delimited "" p))
         (st (close-pipe p)))
    (list (not (= st 0)) (if (eof-object? out) "" out))))

(write
 (list 'cli-errors
       ;; Missing argument to -c / -L / -l / -e / -s must fail non-zero
       (car (run-cli "-q -c"))
       (car (run-cli "-q -L"))
       (car (run-cli "-q -l"))
       (car (run-cli "-q -e"))
       (car (run-cli "-q -s"))
       ;; Unknown switch must fail non-zero
       (car (run-cli "-q --definitely-unknown-switch"))
       ;; Empty / trailing comma --use-srfi= must fail non-zero
       (car (run-cli "-q --use-srfi="))
       (car (run-cli "-q --use-srfi=1,"))
       ;; -e FUNCTION without script file (with -- args) must invoke FUNCTION and exit 0
       (let ((res (run-cli "-q -e '(lambda (args) (write (cdr args)) (newline))' -- alpha beta")))
         (list (not (car res)) (cadr res)))))
(newline)
