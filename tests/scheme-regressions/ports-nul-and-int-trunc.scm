;; Review Round 34: src/ports.cpp NUL-byte filename guards & 32-bit int truncation checks

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. open-file / open-input-file / open-output-file / truncate-file must reject embedded NUL bytes
(let ((bad-path (string-append "/etc/hosts" (string #\nul) "extra")))
  (write (list 'nul-paths
               (car (err-info (lambda () (open-input-file bad-path))))
               (car (err-info (lambda () (open-file bad-path "r"))))
               (car (err-info (lambda () (open-output-file (string-append "/tmp/r34" (string #\nul) "x")))))
               (car (err-info (lambda () (truncate-file (string-append "/tmp/r34" (string #\nul) "x") 0)))))))
(newline)

;; 2. 2^32 must NOT truncate to fd 0 (stdin) or _IONBF / SEEK_SET!
(let ((big (expt 2 32)))
  (write (list 'int-truncation
               (car (err-info (lambda () (fdopen big "r"))))
               (car (err-info (lambda () (fdes->inport big))))
               (car (err-info (lambda () (fdes->outport big))))
               (car (err-info (lambda () (fdes->ports big))))
               (car (err-info (lambda () (close big))))
               (car (err-info (lambda () (seek big 0 SEEK_CUR))))
               (car (err-info (lambda () (ftell big))))
               (car (err-info (lambda () (truncate-file big 0))))
               (car (err-info (lambda () (setvbuf (current-output-port) (+ big _IONBF)))))
               (car (err-info (lambda () (set-port-revealed! (current-output-port) big)))))))
(newline)

;; 3. Negative fd in fdes->inport / fdes->outport must fail cleanly
(write (list 'neg-fdes-port
             (car (err-info (lambda () (fdes->inport -1))))
             (car (err-info (lambda () (fdes->outport -1))))))
(newline)
