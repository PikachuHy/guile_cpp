;; Review R93: JIT SLOW_DISPLAY (2-arg OP_DISPLAY) and SubrDirect display (1-arg display)
;; invoke VM::write_to_port directly from jit_slow_op_c without deopting native JIT frames.
;; When displaying a struct (or list/vector containing a struct) with a custom Scheme printer
;; that calls (call/cc ...) or (make-stack #t), enclosing JIT frames are invisible to
;; make-stack and missing from captured continuations!

(define *saved-k* #f)
(define *seen-stack* #f)

(define (stack-has-name? st target)
  (let ((n (stack-length st)))
    (let lp ((i 0))
      (if (>= i n)
          #f
          (let* ((fr (stack-ref st i))
                 (pr (frame-procedure fr)))
            (if (and (procedure? pr) (eq? (procedure-name pr) target))
                #t
                (lp (+ i 1))))))))

(define vt-stack
  (make-vtable "pw"
               (lambda (obj port)
                 (set! *seen-stack* (make-stack #t))
                 (display (struct-ref obj 0) port))))

(define vt-cc
  (make-vtable "pw"
               (lambda (obj port)
                 (let ((v (call-with-current-continuation
                           (lambda (k)
                             (set! *saved-k* k)
                             (struct-ref obj 0)))))
                   (display v port)))))

(define s-stack (make-struct vt-stack 0 "ok"))
(define s-cc (make-struct vt-cc 0 "first"))

;; Case 1: 2-arg (display obj port) -> OP_DISPLAY -> SLOW_DISPLAY with custom struct printer
(define (r93-display-2arg x sp)
  (display x sp)
  'done-2arg)

;; Case 2: 2-arg (display (list obj) port) -> struct nested inside a pair
(define (r93-display-nested x sp)
  (display x sp)
  'done-nested)

;; Case 3: 1-arg (display obj) -> SubrDirect display with custom struct printer
(define (r93-display-1arg x)
  (display x)
  'done-1arg)

;; Warm up JIT with plain values so all 3 functions compile to native ARM64 JIT!
(let ((warm-sp (open-output-string)))
  (let lp ((i 0))
    (if (< i 50)
        (begin
          (r93-display-2arg "w" warm-sp)
          (r93-display-nested "w" warm-sp)
          (with-output-to-port warm-sp (lambda () (r93-display-1arg "w")))
          (lp (+ i 1))))))

;; Check 1: make-stack inside custom printer sees enclosing JIT caller (2-arg direct)
(define sp1 (open-output-string))
(set! *seen-stack* #f)
(r93-display-2arg s-stack sp1)
(define c1-stack (and *seen-stack* (stack-has-name? *seen-stack* 'r93-display-2arg)))

;; Check 2: make-stack inside custom printer sees enclosing JIT caller (2-arg nested in list)
(define sp2 (open-output-string))
(set! *seen-stack* #f)
(r93-display-nested (list s-stack) sp2)
(define c2-stack (and *seen-stack* (stack-has-name? *seen-stack* 'r93-display-nested)))

;; Check 3: make-stack inside custom printer sees enclosing JIT caller (1-arg SubrDirect)
(define sp3 (open-output-string))
(set! *seen-stack* #f)
(with-output-to-port sp3 (lambda () (r93-display-1arg s-stack)))
(define c3-stack (and *seen-stack* (stack-has-name? *seen-stack* 'r93-display-1arg)))

;; Check 4: call/cc capture & re-entry inside custom printer (2-arg OP_DISPLAY)
;; Wrapper adds a marker AFTER r93-display-cc2 returns; re-entering *saved-k* must
;; resume inside r93-display-cc2 and return to the wrapper!
(define (r93-display-cc2 x sp)
  (display x sp)
  (display ":" sp)
  'after-cc2)

(let ((warm-sp (open-output-string)))
  (let lp ((i 0))
    (if (< i 50)
        (begin
          (r93-display-cc2 "w" warm-sp)
          (lp (+ i 1))))))

(define sp4 (open-output-string))
(define c4-results '())
(let ((runs 0))
  (let ((res (r93-display-cc2 s-cc sp4)))
    (set! runs (+ runs 1))
    (set! c4-results (cons res c4-results))
    (if (= runs 1)
        (*saved-k* "second"))))

;; Check 5: call/cc capture & re-entry inside custom printer (1-arg SubrDirect)
(define (r93-display-cc1 x)
  (display x)
  (display ":")
  'after-cc1)

(let ((warm-sp (open-output-string)))
  (let lp ((i 0))
    (if (< i 50)
        (begin
          (with-output-to-port warm-sp (lambda () (r93-display-cc1 "w")))
          (lp (+ i 1))))))

(define sp5 (open-output-string))
(define c5-results '())
(with-output-to-port sp5
  (lambda ()
    (let ((runs 0))
      (let ((res (r93-display-cc1 s-cc)))
        (set! runs (+ runs 1))
        (set! c5-results (cons res c5-results))
        (if (= runs 1)
            (*saved-k* "second"))))))

(write (list c1-stack c2-stack c3-stack
             (get-output-string sp4) c4-results
             (get-output-string sp5) c5-results))
(newline)
