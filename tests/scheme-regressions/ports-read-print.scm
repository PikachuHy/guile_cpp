;; Round 6 regression test:
;; 1. Vector / uniform vector reader rejects Guile's leading-dot (. x) list extension: #(. (1 2)) / #u8(. (1 2))
;; 2. seek on a pipe port reports misc-error (not-seekable), matching ftell (not EBADF system-error)
;; 3. write-string/partial on a bidirectional ("r+") file port rewinds buffered read/unread input before writing
;; 4. %read-delimited! validates open input port even when buffer slice is empty (start == end)
;; 5. truncated-print validates non-negative #:width and even keyword arguments

(use-modules (ice-9 rdelim) (ice-9 rw) (ice-9 popen))

;; 1. Vector & uniform vector reader must reject leading dot
(define (try-read s)
  (catch 'read-error
    (lambda () (read (open-input-string s)))
    (lambda (k . args) k)))
(define r-vec-dot (try-read "#(. (1 2 3))"))
(define r-vec-dot-nil (try-read "#(. ())"))
(define r-u8-dot (try-read "#u8(. (1 2))"))
(define r-f64-dot (try-read "#f64(. (1.0 2.0))"))

;; 2. seek on a pipe port must not call lseek(-1) -> EBADF
(define pp (open-input-pipe "echo hi"))
(define r-pipe-seek
  (catch #t
    (lambda () (seek pp 0 SEEK_CUR))
    (lambda (k . args) k)))
(close-pipe pp)

;; 3. write-string/partial on r+ file port with buffered read input
(define tmp-path (string-append "guile_cpp_r6_rw_partial_" (number->string (getpid)) ".tmp"))
(let ((out (open-output-file tmp-path)))
  (display "abcdef" out)
  (close-output-port out))
(define r-rw-partial
  (let* ((rw (open-file tmp-path "r+"))
         (c0 (read-char rw))
         (nw (write-string/partial "XY" rw))
         (c1 (read-char rw)))
    (close-port rw)
    (let* ((in (open-input-file tmp-path))
           (contents (read-line in)))
      (close-input-port in)
      (delete-file tmp-path)
      (list c0 nw c1 contents))))

;; 4. %read-delimited! must validate closed / output-only port even on 0-len slice
(define closed-in (open-input-string "abc"))
(close-input-port closed-in)
(define out-only (open-output-string))
(define buf (string-copy "abcd"))
(define r-rd-closed
  (catch 'wrong-type-arg
    (lambda () (%read-delimited! "\n" buf #t closed-in 2 2))
    (lambda (k . args) k)))
(define r-rd-out
  (catch 'wrong-type-arg
    (lambda () (%read-delimited! "\n" buf #t out-only 2 2))
    (lambda (k . args) k)))

;; 5. truncated-print negative width & odd keyword args
(define r-tp-neg
  (catch #t
    (lambda () (call-with-output-string
                 (lambda (p) (truncated-print "hello world" #:port p #:width -5))))
    (lambda (k . args) k)))
(define r-tp-odd
  (catch #t
    (lambda () (call-with-output-string
                 (lambda (p) (truncated-print "hello" #:port))))
    (lambda (k . args) k)))

(write
  (list
    (list 'vec-dot r-vec-dot r-vec-dot-nil r-u8-dot r-f64-dot)
    (list 'pipe-seek r-pipe-seek)
    (list 'rw-partial r-rw-partial)
    (list 'rdelim-empty r-rd-closed r-rd-out)
    (list 'trunc-print r-tp-neg r-tp-odd)))
(newline)
