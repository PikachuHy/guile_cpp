;; Regression test for Rounds 6-7:
;; - print_obj GC rooting during soft-port callbacks (F2)
;; - PortPos line/column tracking with tabs, newlines, and extreme columns (F13)
;; - primitive-move->fdes shared-fd independence (F8)

(use-modules (ice-9 rdelim))

(define (test-soft-port-print-gc)
  (let ((chunks '()))
    (define sp
      (make-soft-port
       (vector
        (lambda (c) (gc) (set! chunks (cons (string c) chunks)))
        (lambda (s) (gc) (set! chunks (cons (string-copy s) chunks)))
        (lambda () (gc))
        #f
        #f)
       "w"))
    (let loop ((i 0))
      (if (< i 8)
          (begin
            (display (string-append "item-" (number->string i)) sp)
            (write-char #\space sp)
            (write (list i (+ i 0.5) (string->symbol (string-append "sym" (number->string i)))
                         (vector 'a 'b)) sp)
            (newline sp)
            (loop (+ i 1)))))
    (let ((out (apply string-append (reverse chunks))))
      (and (> (string-length out) 80)
           (string-contains out "item-7")
           (string-contains out "sym7")))))

(define (test-port-pos-tracking)
  (let ((p (open-output-string)))
    (display "ab\tcd\nef" p)
    (let ((l1 (port-line p))
          (c1 (port-column p)))
      ;; Set column to a huge positive value and advance past tab/char (no UB overflow)
      (set-port-column! p 2147483640)
      (display "\t" p)
      (let ((c2 (port-column p)))
        ;; Set column to negative and emit tab
        (set-port-column! p -3)
        (display "\t" p)
        (let ((c3 (port-column p)))
          (list l1 c1 (>= c2 2147483640) (= c3 0)))))))

(define (test-move-fdes-independent)
  (let* ((pair (pipe))
         (r (car pair))
         (w (cdr pair))
         (r-dup (duplicate-port r "r")))
    ;; Move r-dup to a fresh high fd; closing r should not invalidate r-dup.
    (primitive-move->fdes r-dup 42)
    (close-port r)
    (display "ok\n" w)
    (force-output w)
    (let ((line (read-line r-dup)))
      (close-port r-dup)
      (close-port w)
      (equal? line "ok"))))

(display (list (and (test-soft-port-print-gc) #t)
               (test-port-pos-tracking)
               (test-move-fdes-independent)))
(newline)
