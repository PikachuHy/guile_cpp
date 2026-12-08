;; Only the owner can recursively acquire a locked mutex.
(define (try-and-release mutex)
  (let ((acquired? (try-mutex mutex)))
    (if acquired? (unlock-mutex mutex))
    acquired?))

(let ((mutex (make-recursive-mutex)))
  (lock-mutex mutex)
  (let* ((same-thread (try-and-release mutex))
         (worker (call-with-new-thread (lambda () (try-and-release mutex))))
         (other-thread (join-thread worker)))
    (unlock-mutex mutex)
    (write (list same-thread other-thread))
    (newline)))
