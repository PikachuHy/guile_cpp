;; A worker posts to its live parent. Posting again after join uses a
;; terminated target and must not run a second callback.
(let* ((parent (current-thread))
       (delivery '())
       (worker (call-with-new-thread
                (lambda ()
                  (system-async-mark
                   (lambda ()
                     (set! delivery (cons (eq? (current-thread) parent) delivery)))
                   parent)))))
  (join-thread worker)
  (let ((late (catch #t
                (lambda ()
                  (system-async-mark
                   (lambda () (set! delivery (cons 'late delivery))) worker)
                  'accepted)
                (lambda (key . args) key))))
    (write (list late (reverse delivery)))
    (newline)))
