;; Guile returns an absolute name unchanged, independent of the search list.
;; The directory exists; its child name cannot exist when run by the harness
;; in a new temporary directory.
(let* ((dir (getcwd))
       (unused (string-append dir "/no-such-module")))
  (write (list (equal? dir (search-path '() dir))
               (equal? unused (search-path '() unused '(".scm")))
               (search-path '() "no-such-module")))
  (newline))
