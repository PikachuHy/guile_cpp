;; Removing the entire final component distinguishes absolute and relative names.
(write (list (basename "dir/file" "file")
             (basename "/dir/file" "file")
             (basename "/dir/file.scm" ".scm")))
(newline)
