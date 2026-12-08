;; A three-argument custom throw preserves its key. The four-argument
;; Guile error convention formats the message and its substitutions.
(define (diagnostic arguments)
  (let ((err (open-output-string)))
    (with-error-to-port err
      (lambda ()
        (join-thread
          (call-with-new-thread
            (lambda () (throw 'worker))
            (lambda ignored (apply throw 'weather-key arguments))))))
    (let ((text (get-output-string err)))
      (close-port err)
      (list (if (string-contains text "weather-key") #t #f)
            (if (string-contains text "Forecast rain") #t #f)))))

(write (list (diagnostic (list "place" "Forecast ~A" '(rain)))
             (diagnostic (list "place" "Forecast ~A" '(rain) #f))))
(newline)
