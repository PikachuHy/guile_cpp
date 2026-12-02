(define setting 'first)
(defmacro read-setting ()
  (list 'quote setting))

(define (read-frozen-setting)
  (read-setting))

(write (read-frozen-setting)) (newline)
(set! setting 'second)
(write (read-frozen-setting)) (newline)
