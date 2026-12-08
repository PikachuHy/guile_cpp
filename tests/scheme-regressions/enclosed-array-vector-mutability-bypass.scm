;; Regression: enclosed arrays (`enclose-array`) are not general vectors (`vector?` => #f)
;; and must reject mutation through vector primitives (`vector-set!`, `vector-fill!`,
;; `vector-move-left!`, `vector-move-right!`) with `wrong-type-arg`.

(define (err-or-tag thunk)
  (catch #t
    (lambda () (thunk) 'mutated)
    (lambda (key . args) key)))

(let ((ea (enclose-array (make-array 10 2 3) 1)))
  (write (list (vector? ea)
               (err-or-tag (lambda () (vector-set! ea 0 'bad)))
               (err-or-tag (lambda () (vector-fill! ea 'bad)))
               (err-or-tag (lambda () (vector-move-left! #(99) 0 1 ea 0)))
               (err-or-tag (lambda () (vector-move-right! #(99) 0 1 ea 0)))
               (let ((row0 (array-ref ea 0)))
                 (if (array? row0) (array->list row0) row0))))
  (newline))
