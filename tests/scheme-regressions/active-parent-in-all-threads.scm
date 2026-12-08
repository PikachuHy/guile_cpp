;; The parent remains live throughout the worker, regardless of scheduling.
(let* ((parent (current-thread))
       (worker (call-with-new-thread
                (lambda ()
                  (let ((live (all-threads)) (self (current-thread)))
                    (list (and (memq parent live) #t)
                          (and (memq self live) #t)
                          (not (eq? parent self))))))))
  (write (join-thread worker))
  (newline))
