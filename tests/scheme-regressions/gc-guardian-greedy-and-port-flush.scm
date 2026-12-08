;; Review R107: GC non-greedy guardian ordering & revealed/unowned port GC flush
;; 1. Non-greedy guardian ((make-guardian) / (make-guardian #f)) must NOT collect
;;    a guarded child that is still reachable from another guarded parent on the
;;    same GC cycle; a greedy guardian ((make-guardian #t)) collects both.
;; 2. File ports with revealed > 0 (port->fdes) or !owns_fd (fdes->outport) must
;;    still flush buffered output on GC without closing the revealed fd.

(define (scrub-stack n)
  (if (> n 0) (+ 1 (scrub-stack (- n 1))) 0))

;; 1a. Non-greedy guardian: parent -> child must collect parent first, then child
(define (test-non-greedy-order)
  (let ((g (make-guardian #f)))
    (let ()
      (let* ((child (cons 'child 1))
             (parent (cons 'parent child)))
        (g child)
        (g parent)
        #t))
    (scrub-stack 64)
    (gc) (gc)
    (let* ((first (g))
           (second-same-gc (g)))
      ;; Now drop `first` (which was parent) and collect again
      (let ((tag1 (and (pair? first) (car first)))
            (tag2 second-same-gc))
        (set! first #f)
        (scrub-stack 64)
        (gc) (gc)
        (let* ((third (g))
               (fourth (g)))
          (list tag1 tag2 (and (pair? third) (car third)) fourth))))))

;; 1b. Greedy guardian: collects both parent and child in same GC cycle
(define (test-greedy-both)
  (let ((g (make-guardian #t)))
    (let ()
      (let* ((child (cons 'child 2))
             (parent (cons 'parent child)))
        (g child)
        (g parent)
        #t))
    (scrub-stack 64)
    (gc) (gc)
    (let* ((a (g))
           (b (g))
           (c (g))
           (tags (list (and (pair? a) (car a)) (and (pair? b) (car b)))))
      (list (and (memq 'parent tags) #t)
            (and (memq 'child tags) #t)
            c))))

;; 2. Revealed port (port->fdes) & unowned port (fdes->outport) flush on GC
;;    while keeping the underlying fd open.
(define (read-all-file path)
  (call-with-input-file path
    (lambda (p)
      (let loop ((cs '()))
        (let ((c (read-char p)))
          (if (eof-object? c)
              (list->string (reverse cs))
              (loop (cons c cs))))))))

(define (test-revealed-port-flush)
  (let ((tmp1 (string-append "/tmp/guile_r107_rev_" (number->string (getpid)) ".txt"))
        (tmp2 (string-append "/tmp/guile_r107_fdes_" (number->string (getpid)) ".txt")))
    (let ((fd1 (let ((p (open-output-file tmp1)))
                 (let ((fd (port->fdes p)))
                   (display "revealed-buf" p)
                   fd))))
      (scrub-stack 64)
      (gc) (gc)
      ;; fd1 must still be open, and buffered data must have been flushed on GC!
      (let ((content1 (read-all-file tmp1)))
        (close-fdes fd1)
        (let ((fd2 (open-fdes tmp2 (logior O_WRONLY O_CREAT O_TRUNC) #o600)))
          (let ()
            (let ((p2 (fdes->outport fd2)))
              (display "fdes-outport-buf" p2)
              #t))
          (scrub-stack 64)
          (gc) (gc)
          (let ((content2 (read-all-file tmp2)))
            (close-fdes fd2)
            (delete-file tmp1)
            (delete-file tmp2)
            (list content1 content2)))))))

(write (list (test-non-greedy-order)
             (test-greedy-both)
             (test-revealed-port-flush)))
(newline)
