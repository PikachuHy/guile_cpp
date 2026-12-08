;; Review Round 39: case-insensitive symbol/keyword write-read roundtrip, set-port-revealed! negative check,
;; Closure/Struct print GC roots on soft port

(define (err-key thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k . args) k)))

;; 1. Case-insensitive mode: uppercase symbol & keyword must quote as #{...}# and roundtrip
(let ((saved (read-options)))
  (read-enable 'case-insensitive)
  (let* ((sym (string->symbol "MixedCase"))
         (kw (symbol->keyword sym))
         (s-str (object->string sym))
         (k-str (object->string kw))
         (s-back (call-with-input-string s-str read))
         (k-back (call-with-input-string k-str read)))
    (read-options saved)
    (write (list 'ci-roundtrip s-str k-str (eq? sym s-back) (eq? kw k-back)))))
(newline)

;; 2. set-port-revealed! must reject negative counts
(let ((p (open-output-string)))
  (let ((e1 (err-key (lambda () (set-port-revealed! p -1))))
        (e2 (err-key (lambda () (set-port-revealed! p -100)))))
    (close-port p)
    (write (list 'revealed-neg e1 e2))))
(newline)

;; 3. Printing closures and structs to a GC-triggering soft port
(let* ((out '())
       (sp (make-soft-port
            (vector (lambda (c) (gc) (set! out (cons (string c) out)))
                    (lambda (s) (gc) (set! out (cons s out)))
                    #f #f #f)
            "w"))
       (fn (lambda (a b . c) (+ a b)))
       (vt (make-vtable-vtable "pw" 0 #f))
       (st (make-struct vt 0 'x)))
  (write fn sp)
  (write-char #\| sp)
  (write st sp)
  (close-port sp)
  (let ((txt (apply string-append (reverse out))))
    (write (list 'soft-print-gc
                 (and (string-contains txt "#<procedure") #t)
                 (and (string-contains txt "(a b . c)") #t)
                 (and (string-contains txt "#<") #t)))))
(newline)
