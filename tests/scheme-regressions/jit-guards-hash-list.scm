;; Round 1 adversarial review regression test:
;; 1) JIT display custom struct printer rebinding + in same basic block
;; 2) JIT display custom struct printer shadowing car via module-define! (fast_sym_epoch)
;; 3) VM + JIT hashq-set! mutating current-module obarray to shadow car in same basic block
;; 4) JIT 5..8-arg SubrDirect (list ...) nursery allocation with Frame-Mode spill slots
;; 5) JIT weak hash table lookup / store

;; --- Test 1: display custom struct printer rebinding global + in same basic block ---
(define *printer-mode* #f)
(define *saved-plus* +)
(define *test-vt*
  (make-vtable-vtable "pr" 0
                      (lambda (s port)
                        (display "<custom>" port)
                        (cond
                         ((eq? *printer-mode* 'rebind-plus)
                          (set! + (lambda (a b) (* a b))))
                         ((eq? *printer-mode* 'shadow-car)
                          (module-define! (current-module) 'car (lambda (x) 'shadowed-car)))))))
(define *test-struct* (make-struct *test-vt* 0))

(define (test-display-rebind obj port a b)
  (let ((s1 (+ a b)))
    (display obj port)
    (let ((s2 (+ a b)))
      (list s1 s2))))

(let loop ((i 0))
  (if (< i 50)
      (begin
        (let ((p (open-output-string)))
          (test-display-rebind *test-struct* p 3 4))
        (loop (+ i 1)))))

(set! *printer-mode* 'rebind-plus)
(let* ((p (open-output-string))
       (res (test-display-rebind *test-struct* p 3 4)))
  (set! + *saved-plus*)
  (set! *printer-mode* #f)
  (write (list 'display-rebind-plus res (get-output-string p)))
  (newline))

;; --- Test 2: display custom struct printer shadowing car via module-define! (fast_sym_epoch) ---
(define (test-display-shadow obj port pr)
  (let ((c1 (car pr)))
    (display obj port)
    (let ((c2 (car pr)))
      (list c1 c2))))

(let loop ((i 0))
  (if (< i 50)
      (begin
        (let ((p (open-output-string)))
          (test-display-shadow *test-struct* p '(10 . 20)))
        (loop (+ i 1)))))

(set! *printer-mode* 'shadow-car)
(let* ((p (open-output-string))
       (res (test-display-shadow *test-struct* p '(10 . 20))))
  (hashq-remove! (module-obarray (current-module)) 'car)
  (set! *printer-mode* #f)
  (write (list 'display-shadow-car res (get-output-string p)))
  (newline))

;; --- Test 3: hashq-set! mutating current-module obarray in same basic block ---
(define (test-obarray-car ht p var)
  (let ((a (car p)))
    (hashq-set! ht 'car var)
    (list a (car p))))

(let ((ob (module-obarray (current-module)))
      (dummy (make-hash-table)))
  (let loop ((i 0))
    (if (< i 50)
        (begin
          (test-obarray-car dummy '(10 . 20) 0)
          (loop (+ i 1)))))
  (let ((res (test-obarray-car ob '(10 . 20) (make-variable (lambda (x) 777)))))
    (hashq-remove! ob 'car)
    (write (list 'obarray-shadow-car res))
    (newline)))

;; --- Test 4: 5..8-arg SubrDirect (list ...) in pure Frame-Mode fn with spill slots ---
(define (id x) x)
(define (make-6-list a b c d e f)
  (let ((x0 (id a))
        (x1 (id b))
        (x2 (id c))
        (x3 (id d))
        (x4 (id e))
        (x5 (id f)))
    (list x0 x1 x2 x3 x4 x5)))

(define (run-list6 n)
  (let loop ((i 0) (acc 0))
    (if (= i n)
        acc
        (let ((lst (make-6-list i (+ i 1) (+ i 2) (+ i 3) (+ i 4) (+ i 5))))
          (loop (+ i 1) (+ acc (car lst)))))))

(write (list 'list6 (run-list6 200)))
(newline)

;; --- Test 5: weak hash table lookup in JIT ---
(define (test-weak-ht)
  (let ((ht (make-weak-value-hash-table 16))
        (kept (cons 'stay 'here)))
    (let loop ((i 0))
      (if (< i 60)
          (begin
            (hashq-set! ht 'tmp (cons i i))
            (hashq-set! ht 'keep kept)
            (hashq-ref ht 'keep)
            (loop (+ i 1)))))
    (gc)
    (list (hashq-ref ht 'tmp 'gone) (hashq-ref ht 'keep))))

(write (list 'weak-ht (test-weak-ht)))
(newline)
