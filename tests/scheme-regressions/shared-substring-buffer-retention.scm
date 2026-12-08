;; Reproduces: Unbounded StringBuf memory retention via substring/shared
;;             (src/strings.cpp:35-38, include/guile_cpp/scm.hpp:235-267)
;;
;; `substring/shared` / `make-shared-substring` holds a `std::shared_ptr<StringBuf>`
;; referencing the entire original `std::string`. Retaining 20 tiny 1-byte slices
;; (20 bytes total logical text) cut from temporary 1 MB strings keeps all 20 MB
;; of backing buffers pinned across `(gc)`.

(define (live-heap-metric)
  (let ((st (gc-stats)))
    (cond ((assq 'live-bytes st) => cdr)
          ((assq 'bytes-malloced st) => cdr)
          (else 0))))

(gc)
(define before-bytes (live-heap-metric))

(define tiny-slices
  (let lp ((i 0) (acc '()))
    (if (= i 20)
        acc
        (lp (+ i 1)
            (cons (substring/shared (make-string 1000000 #\a) 0 1) acc)))))

(gc)
(define after-bytes (live-heap-metric))
(define logical-chars (apply + (map string-length tiny-slices)))
(define retained-delta (- after-bytes before-bytes))

;; Expected: 20 chars of surviving substrings should not pin > 2 MB of dead buffers.
;; Actual on guile_cpp: retains ~20,005,500 bytes (> 20 MB).
(write (list logical-chars (< retained-delta 2000000)))
(newline)
