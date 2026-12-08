;; Reproduces: `#;` datum comment bugs, `read-hash-extend` validation & `#|` override,
;;             EOF `\x` invalid char construction, `simple-format` validation/return,
;;             soft-port `"a"` mode, and `setvbuf` `port-mode` sync
;;             (src/read.cpp:56-85, 142-155, 299-303, 620-637;
;;              src/ports.cpp:427-453, 707-711, 867-870, 979-1022, 1064-1077)

;; 1. `#;` datum comments before `)`, before `.`, and at EOF
(define dc-close
  (catch #t (lambda () (call-with-input-string "(1 #;2)" read)) (lambda (k . a) k)))
(define dc-dot
  (catch #t (lambda () (call-with-input-string "(1 #;2 . 3)" read)) (lambda (k . a) k)))
(define dc-eof
  (catch #t (lambda () (call-with-input-string "#;" read) 'no-err) (lambda (k . a) k)))

;; 2. String `\x` at EOF must NOT pass an invalid char (>= char-code-limit) in error args
(define hex-eof-valid-args
  (catch 'read-error
    (lambda () (call-with-input-string "\"\\x" read) #f)
    (lambda (k subr msg args rest)
      (or (null? args)
          (not (char? (car args)))
          (< (char->integer (car args)) char-code-limit)))))

;; 3. `read-hash-extend` procedure validation and `#|` override
(define rhe-type
  (catch #t (lambda () (read-hash-extend #\~ 123) 'accepted-non-proc) (lambda (k . a) k)))
(define rhe-bar
  (begin
    (read-hash-extend #\| (lambda (c p) (read-char p) (read-char p) (read-char p) 'custom-bar))
    (let ((r (call-with-input-string "#|x|#" read)))
      (read-hash-extend #\| #f)
      (if (eof-object? r) 'got-eof r))))

;; 4. `simple-format` validation & #<unspecified> return value
(define sf-bad-opt
  (catch #t (lambda () (simple-format #f "~d" 42)) (lambda (k . a) k)))
(define sf-extra-args
  (catch #t (lambda () (simple-format #f "hi" 1 2)) (lambda (k . a) k)))
(define sf-inport
  (catch #t (lambda () (simple-format (open-input-string "x") "")) (lambda (k . a) k)))
(define sf-unspec
  (unspecified? (simple-format (open-output-string) "hi")))

;; 5. `make-soft-port` `"a"` mode & `setvbuf` updating `port-mode`
(define soft-append-out
  (output-port? (make-soft-port (vector write-char #f #f #f #f) "a")))
(define setvbuf-mode
  (let* ((pr (pipe)) (w (cdr pr)))
    (setvbuf w _IONBF)
    (let ((m (port-mode w)))
      (close-port (car pr))
      (close-port w)
      m)))

(write (list dc-close
             dc-dot
             dc-eof
             hex-eof-valid-args
             rhe-type
             rhe-bar
             sf-bad-opt
             sf-extra-args
             sf-inport
             sf-unspec
             soft-append-out
             setvbuf-mode))
(newline)
