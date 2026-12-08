;; Reproduces: Heap Use-After-Free across StringBuf GC compaction + read-only mutation
;;             (src/gc.cpp:1493-1521, src/ports.cpp:427-453, 1084-1106, src/print.cpp:151-173)
;;
;; `Heap::sweep()` compacts `StringBuf::data` in-place when `span * 4 < cap`, freeing
;; the old `char*` buffer while `simple-format`, `write`, and `%read-delimited!` still
;; hold cached `std::string_view` / `char*` pointers across Scheme callbacks that run GC!
;; Also checks that `%read-delimited!` rejects read-only destination strings.

(use-modules (ice-9 rdelim))

;; 1. UAF in simple-format across custom struct printer running GC
(define fmt-res
  (let* ((big (make-string 2000 #\x))
         (_ (begin (string-set! big 100 #\~) (string-set! big 101 #\A)))
         (fmt (substring/shared big 100 110))
         (vt (make-vtable "pw"
                          (lambda (o port)
                            (gc)
                            (do ((i 0 (+ i 1))
                                 (a '() (cons (make-string 2000 #\Z) a)))
                                ((= i 200)))
                            (display "OK" port)))))
    (set! big #f)
    (simple-format #f fmt (make-struct vt 0))))

;; 2. UAF in write on soft-port write-char callback running GC
(define write-res
  (let* ((big (make-string 2000 #\a))
         (sub (substring/shared big 100 110))
         (out "")
         (p (make-soft-port
             (vector (lambda (c)
                       (gc)
                       (do ((i 0 (+ i 1))
                            (a '() (cons (make-string 2000 #\Z) a)))
                           ((= i 200)))
                       (set! out (string-append out (string c))))
                     #f #f #f #f)
             "w")))
    (set! big #f)
    (write sub p)
    out))

;; 3. UAF in %read-delimited! on soft-port read-char callback running GC
(define rdelim-res
  (let* ((big (make-string 2000 #\,))
         (delims (substring/shared big 100 101))
         (buf (make-string 5 #\.))
         (n 0)
         (p (make-soft-port
             (vector #f #f #f
                     (lambda ()
                       (set! n (+ n 1))
                       (if (> n 5)
                           (eof-object)
                           (begin
                             (gc)
                             (do ((i 0 (+ i 1))
                                  (a '() (cons (make-string 2000 #\Z) a)))
                                 ((= i 200)))
                             #\Z)))
                     #f)
             "r")))
    (set! big #f)
    (let ((rv (%read-delimited! delims buf #t p)))
      (cons buf (equal? rv '(#f . 5))))))

;; 4. %read-delimited! must not mutate read-only strings
(define ro-check
  (let ((ro (substring/read-only "hello" 0 5)))
    (catch #t
      (lambda ()
        (%read-delimited! "\n" ro #t (open-input-string "WORLD\n"))
        'mutated-read-only!)
      (lambda (k . a)
        (and (string=? ro "hello") 'rejected)))))

(write (list fmt-res write-res rdelim-res ro-check))
(newline)
