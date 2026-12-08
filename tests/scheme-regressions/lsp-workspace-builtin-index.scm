;; Round 103: guile-lsp/workspace.scm C++ builtin indexer must index hash-ref/hashq-set!/etc.,
;; memq/member/assq/assoc/assq-ref/assoc-set!, and $sin/$abs in their respective src/*.cpp files.

(define *repo-root* (dirname (dirname (dirname (car (command-line))))))
(set! %load-path (cons (string-append *repo-root* "/lsp") %load-path))
(use-modules (srfi srfi-13)
             (guile-lsp workspace))

(define ws (make-workspace))
(ws-add-root! ws *repo-root*)

(define (lookup-file sym)
  (let ((loc (ws-lookup-builtin-location ws sym)))
    (and loc
         (let* ((uri (car loc))
                (idx (string-rindex uri #\/)))
           (if idx (substring uri (+ idx 1)) uri)))))

(write (list (lookup-file "hash-ref")
             (lookup-file "hashq-set!")
             (lookup-file "hashv-remove!")
             (lookup-file "memq")
             (lookup-file "member")
             (lookup-file "assq")
             (lookup-file "assoc")
             (lookup-file "assq-ref")
             (lookup-file "assoc-set!")
             (lookup-file "$sin")))
(newline)
