;; ============================================================================
;; guile-lsp/workspace.scm — Multi-File Workspace & Module Indexer
;;
;; Maintains:
;;   - Open document analyses (URI -> analysis)
;;   - Indexed workspace files (URI -> analysis)
;;   - Module name ("a b" -> URI) mapping
;;   - Negative module resolution cache & per-workspace cycle guard
;;   - Search paths (workspace roots + configured load-paths + %load-path)
;; ============================================================================

(define-module (guile-lsp workspace)
  #:use-module (srfi srfi-1)
  #:use-module (srfi srfi-13)
  #:use-module (ice-9 rdelim)
  #:use-module (guile-lsp compat)
  #:use-module (guile-lsp json)
  #:use-module (guile-lsp parser)
  #:use-module (guile-lsp builtins)
  #:use-module (guile-lsp analyzer)
  #:export (make-workspace
            ws-roots
            ws-open-docs
            ws-all-docs
            ws-mod-to-uri
            ws-load-paths
            ws-add-root!
            ws-add-load-path!
            ws-scan-roots!
            ws-open-document!
            ws-update-document!
            ws-index-disk-document!
            ws-close-document!
            ws-delete-document!
            ws-invalidate-neg-cache!
            ws-get-analysis
            ws-resolve-module-uri
            ws-resolve-module-exports
            ws-lookup-module-binding
            ws-lookup-indexed-module-binding
            ws-lookup-builtin-location
            ws-find-all-symbols
            ws-all-module-names
            ws-path-allowed?
            scheme-file?
            read-file-contents))

(define (make-workspace)
  (vector 'workspace
          '()                    ; 1: roots (list of normalized dir paths)
          '()                    ; 2: load-paths (list of normalized dir paths)
          (make-hash-table 64)   ; 3: open-docs (uri -> analysis)
          (make-hash-table 128)  ; 4: all-docs (uri -> analysis)
          (make-hash-table 128)  ; 5: mod-to-uri ("a b" -> uri)
          #f                     ; 6: lazy builtin-loc-map (sym -> (uri line col1 col2))
          (make-hash-table 32)   ; 7: analyzing-uris (uri -> #t) per-workspace cycle guard
          (make-hash-table 128)  ; 8: neg-mod-cache ("a b" -> #t) negative lookup cache
          (make-hash-table 16)   ; 9: open-sources (uri -> source string) for cyclic open docs
          ))

(define (ws-roots ws) (vector-ref ws 1))
(define (ws-load-paths ws) (vector-ref ws 2))
(define (ws-open-docs ws) (vector-ref ws 3))
(define (ws-all-docs ws) (vector-ref ws 4))
(define (ws-mod-to-uri ws) (vector-ref ws 5))
(define (ws-analyzing-uris ws) (vector-ref ws 7))
(define (ws-neg-mod-cache ws) (vector-ref ws 8))
(define (ws-open-sources ws) (vector-ref ws 9))

(define (ws-invalidate-neg-cache! ws)
  (vector-set! ws 8 (make-hash-table 128)))

(define (strip-trailing-slashes p)
  (let ((n (string-length p)))
    (let loop ((end n))
      (if (and (> end 1) (char=? (string-ref p (- end 1)) #\/))
          (loop (- end 1))
          (if (= end n) p (substring p 0 end))))))

(define (join-path dir rel)
  (let ((d (strip-trailing-slashes dir)))
    (if (string=? d "/")
        (string-append "/" rel)
        (string-append d "/" rel))))

(define (ws-add-root! ws dir)
  (when (and (string? dir) (> (string-length dir) 0))
    (let ((norm (strip-trailing-slashes dir)))
      (unless (member norm (ws-roots ws))
        (vector-set! ws 1 (cons norm (ws-roots ws)))
        (ws-invalidate-neg-cache! ws)))))

(define (ws-add-load-path! ws dir)
  (when (and (string? dir) (> (string-length dir) 0))
    (let ((norm (strip-trailing-slashes dir)))
      (unless (member norm (ws-load-paths ws))
        (vector-set! ws 2 (cons norm (ws-load-paths ws)))
        (ws-invalidate-neg-cache! ws)))))

(define *max-source-bytes* (* 4 1024 1024))

;; Pure-Scheme lexical + symlink canonicalization fallback for GNU Guile 1.8.8
;; where `canonicalize-path` (introduced in Guile 2.0 / guile_cpp) is absent.
(define (fallback-canonical-path p)
  (catch #t
    (lambda ()
      ;; Require target to exist
      (stat p)
      (let* ((abs-p (if (char=? (string-ref p 0) #\/)
                        p
                        (string-append (getcwd) "/" p))))
        (let resolve ((cur abs-p) (hops 0))
          (if (> hops 32)
              #f
              (let ((parts (filter (lambda (s) (and (> (string-length s) 0)
                                                    (not (string=? s "."))))
                                   (string-split cur #\/))))
                (let step ((xs parts) (acc '()))
                  (if (null? xs)
                      (if (null? acc)
                          "/"
                          (string-append "/" (string-join (reverse acc) "/")))
                      (let ((seg (car xs)))
                        (if (string=? seg "..")
                            (step (cdr xs) (if (pair? acc) (cdr acc) '()))
                            (let* ((next-acc (cons seg acc))
                                   (prefix (string-append "/" (string-join (reverse next-acc) "/")))
                                   (lst (catch #t (lambda () (lstat prefix)) (lambda _ #f))))
                              (if (and lst (eq? (stat:type lst) 'symlink))
                                  (let* ((target (readlink prefix))
                                         (parent (if (null? acc)
                                                     "/"
                                                     (string-append "/" (string-join (reverse acc) "/"))))
                                         (base (if (and (> (string-length target) 0)
                                                        (char=? (string-ref target 0) #\/))
                                                   target
                                                   (join-path parent target)))
                                         (rest (cdr xs))
                                         (rebuilt (if (null? rest)
                                                      base
                                                      (join-path base (string-join rest "/")))))
                                    (resolve rebuilt (+ hops 1)))
                                  (step (cdr xs) next-acc))))))))))))
    (lambda _ #f)))

(define (safe-canonical-path p)
  (if (and (string? p) (> (string-length p) 0) (not (string-index p #\nul)))
      (if (defined? 'canonicalize-path)
          (catch #t (lambda () (canonicalize-path p)) (lambda _ #f))
          (fallback-canonical-path p))
      #f))

(define (path-within-dir? canon-path canon-dir)
  (and canon-path canon-dir
       (let ((dlen (string-length canon-dir))
             (plen (string-length canon-path)))
         (or (string=? canon-path canon-dir)
             (and (> plen dlen)
                  (string-prefix? canon-dir canon-path)
                  (or (and (> dlen 0) (char=? (string-ref canon-dir (- dlen 1)) #\/))
                      (char=? (string-ref canon-path dlen) #\/)))))))

(define (ws-path-allowed? ws path)
  (let ((cp (safe-canonical-path path)))
    (and cp
         (let loop ((dirs (append (ws-roots ws)
                                  (ws-load-paths ws)
                                  (if (defined? '%load-path) %load-path '()))))
           (if (null? dirs)
               #f
               (let ((cd (safe-canonical-path (car dirs))))
                 (if (path-within-dir? cp cd)
                     #t
                     (loop (cdr dirs)))))))))

(define (read-file-contents path)
  (if (not (and (string? path) (> (string-length path) 0) (not (string-index path #\nul))))
      #f
      (catch #t
        (lambda ()
          (let ((st (stat path)))
            (if (or (not (eq? (stat:type st) 'regular))
                    (> (stat:size st) *max-source-bytes*))
                #f
                (call-with-input-file path
                  (lambda (port)
                    (when (and (not *byte-strings?*) (defined? 'set-port-encoding!))
                      (catch #t (lambda () (set-port-encoding! port "UTF-8")) (lambda _ #f)))
                    (let ((out (open-output-string)))
                      (let loop ((total 0))
                        (let ((line (read-line port 'concat)))
                          (cond
                            ((eof-object? line) (get-output-string out))
                            ((> (+ total (string-length line)) *max-source-bytes*) #f)
                            (else
                             (display line out)
                             (loop (+ total (string-length line)))))))))))))
        (lambda _ #f))))

(define (scheme-file? name)
  (or (string-suffix? ".scm" name)
      (string-suffix? ".sld" name)
      (string-suffix? ".ss" name)
      (string-suffix? ".guile" name)))

(define (ignored-dir? name)
  (or (string=? name ".")
      (string=? name "..")
      (string-prefix? "." name)
      (string=? name "node_modules")
      (string=? name "build")
      (string=? name "bazel-bin")
      (string=? name "bazel-out")
      (string=? name "bazel-testlogs")
      (string-prefix? "bazel-" name)
      (string=? name "target")
      (string=? name "dist")
      (string=? name "__pycache__")))

(define (find-scheme-files-in-dir root max-files)
  (let* ((norm-root (strip-trailing-slashes root))
         (found '())
         (count 0)
         (visited (make-hash-table 64))
         (canon-root (safe-canonical-path norm-root)))
    (define (mark-dir-visited! dir)
      (let ((st (catch #t (lambda () (stat dir)) (lambda _ #f))))
        (if st
            (let ((key (cons (stat:dev st) (stat:ino st))))
              (if (hash-ref visited key #f)
                  #f
                  (begin (hash-set! visited key #t) #t)))
            #f)))
    (define (walk dir depth)
      (when (and (< count max-files) (< depth 10) (mark-dir-visited! dir))
        (catch #t
          (lambda ()
            (let ((ds (opendir dir)))
              (dynamic-wind
                (lambda () #f)
                (lambda ()
                  (let loop ()
                    (let ((entry (readdir ds)))
                      (when (and (not (eof-object? entry)) (< count max-files))
                        (unless (or (string=? entry ".") (string=? entry ".."))
                          (let ((full (join-path dir entry)))
                            (let ((lst (catch #t (lambda () (lstat full)) (lambda _ #f))))
                              (when lst
                                (let* ((ltp (stat:type lst))
                                       (st (if (eq? ltp 'symlink)
                                               (and (path-within-dir? (safe-canonical-path full) canon-root)
                                                    (catch #t (lambda () (stat full)) (lambda _ #f)))
                                               lst)))
                                  (when st
                                    (let ((tp (stat:type st)))
                                      (cond
                                        ((eq? tp 'directory)
                                         (unless (ignored-dir? entry)
                                           (walk full (+ depth 1))))
                                        ((and (eq? tp 'regular) (scheme-file? entry))
                                         (set! found (cons full found))
                                         (set! count (+ count 1)))))))))))
                        (loop)))))
                (lambda ()
                  (catch #t (lambda () (closedir ds)) (lambda _ #f))))))
          (lambda _ #f))))
    (when (and canon-root (catch #t (lambda () (and (file-exists? norm-root) (file-is-directory? norm-root))) (lambda _ #f)))
      (walk norm-root 0))
    (reverse found)))

(define (mod-parts->key parts)
  (string-join parts " "))

(define *scheme-module-exts* '(".scm" ".sld" ".ss" ".guile"))

(define (safe-mod-parts? parts)
  (and (pair? parts)
       (let loop ((xs parts))
         (if (null? xs)
             #t
             (let ((p (car xs)))
               (if (and (string? p)
                        (> (string-length p) 0)
                        (not (string=? p "."))
                        (not (string=? p ".."))
                        (not (string-index p #\/))
                        (not (string-index p #\\))
                        (not (string-index p #\nul)))
                   (loop (cdr xs))
                   #f))))))

(define (unregister-doc-module! ws uri)
  (let ((stale '()))
    (hash-for-each
     (lambda (k v)
       (when (equal? v uri)
         (set! stale (cons k stale))))
     (ws-mod-to-uri ws))
    (for-each (lambda (k) (hash-remove! (ws-mod-to-uri ws) k)) stale)))

(define (register-doc-module! ws uri analysis)
  (unregister-doc-module! ws uri)
  (let ((mname (analysis-module-name analysis)))
    (when mname
      (let ((key (mod-parts->key mname)))
        (hash-set! (ws-mod-to-uri ws) key uri)
        (hash-remove! (ws-neg-mod-cache ws) key)))))

;; Resolve module path ("a" "b") -> file URI (checking indexed modules, roots, load-paths, %load-path)
(define (ws-resolve-module-uri ws mod-parts)
  (if (not (safe-mod-parts? mod-parts))
      #f
      (let* ((key (mod-parts->key mod-parts))
             (indexed (hash-ref (ws-mod-to-uri ws) key #f)))
        (cond
          (indexed indexed)
          ((hash-ref (ws-neg-mod-cache ws) key #f) #f)
          (else
           (let ((rel-base (string-join mod-parts "/"))
                 (search-dirs (append (ws-load-paths ws)
                                      (ws-roots ws)
                                      (map (lambda (r) (join-path r "frontend")) (ws-roots ws))
                                      (map (lambda (r) (join-path r "server")) (ws-roots ws))
                                      (map (lambda (r) (join-path r "src")) (ws-roots ws))
                                      (map (lambda (r) (join-path r "lib")) (ws-roots ws))
                                      (map (lambda (r) (join-path r "scheme")) (ws-roots ws))
                                      (if (defined? '%load-path) %load-path '()))))
             (let dloop ((dirs search-dirs))
               (if (null? dirs)
                   (begin
                     (hash-set! (ws-neg-mod-cache ws) key #t)
                     #f)
                   (let eloop ((exts *scheme-module-exts*))
                     (if (null? exts)
                         (dloop (cdr dirs))
                         (let* ((cand (join-path (car dirs) (string-append rel-base (car exts))))
                                (st (catch #t (lambda () (stat cand)) (lambda _ #f))))
                           (if (and st (eq? (stat:type st) 'regular) (ws-path-allowed? ws cand))
                               (let ((u (path->uri cand)))
                                 (hash-set! (ws-mod-to-uri ws) key u)
                                 u)
                               (eloop (cdr exts))))))))))))))

;; Lightweight export extraction for cyclic imports without running Pass 2
(define (extract-exports-from-source ws uri src)
  (let ((ana (analyze-guile-document uri src 'top-only)))
    (let ((exps (analysis-exports ana)))
      (cond
        ((pair? exps) exps)
        ((analysis-module-name ana) '())
        (else (hash-fold (lambda (k _v acc) (cons k acc)) '() (analysis-top-bindings ana)))))))

;; Ensure a module URI is parsed and return its analysis
(define (ws-ensure-analyzed! ws uri)
  (or (hash-ref (ws-open-docs ws) uri #f)
      (hash-ref (ws-all-docs ws) uri #f)
      (let ((analyzing (ws-analyzing-uris ws)))
        (if (hash-ref analyzing uri #f)
            #f
            (let* ((path (uri->path uri))
                   (src (or (hash-ref (ws-open-sources ws) uri #f)
                            (and path (ws-path-allowed? ws path) (read-file-contents path)))))
              (if src
                  (dynamic-wind
                    (lambda () (hash-set! analyzing uri #t))
                    (lambda ()
                      (let ((ana (analyze-guile-document uri src (ws-make-resolver ws))))
                        (hash-set! (ws-all-docs ws) uri ana)
                        (register-doc-module! ws uri ana)
                        ana))
                    (lambda () (hash-remove! analyzing uri)))
                  #f))))))

(define (uri-in-workspace-paths? ws uri)
  (let ((p (uri->path uri)))
    (and p
         (let ((cp (safe-canonical-path p)))
           (and cp
                (any (lambda (r) (path-within-dir? cp (safe-canonical-path r)))
                     (append (ws-roots ws) (ws-load-paths ws))))))))

(define (ws-resolve-module-exports ws mod-parts)
  (let ((uri (ws-resolve-module-uri ws mod-parts)))
    (cond
      ((and uri (or (hash-ref (ws-open-docs ws) uri #f)
                    (hash-ref (ws-all-docs ws) uri #f)))
       => (lambda (ana)
            (let ((exps (analysis-exports ana)))
              (cond
                ((pair? exps) exps)
                ((analysis-module-name ana) '())
                (else (hash-fold (lambda (k _v acc) (cons k acc)) '() (analysis-top-bindings ana)))))))
      ;; For non-workspace stdlib/runtime modules, prefer the live Guile interface table (instant!)
      ((and (or (not uri) (not (uri-in-workspace-paths? ws uri)))
            (lookup-guile-module-exports mod-parts))
       => (lambda (exps) exps))
      (uri
       (let ((ana (ws-ensure-analyzed! ws uri)))
         (cond
           (ana
            (let ((exps (analysis-exports ana)))
              (cond
                ((pair? exps) exps)
                ;; A define-module with no #:export exports nothing (do not leak private bindings)
                ((analysis-module-name ana) '())
                ;; Non-module script: expose top-level bindings
                (else (hash-fold (lambda (k _v acc) (cons k acc)) '() (analysis-top-bindings ana))))))
           ;; Cyclic import currently being analyzed: extract exports from header without recursing
           ((hash-ref (ws-analyzing-uris ws) uri #f)
            (let* ((path (uri->path uri))
                   (src (or (hash-ref (ws-open-sources ws) uri #f)
                            (and path (ws-path-allowed? ws path) (read-file-contents path)))))
              (if src (extract-exports-from-source ws uri src) #f)))
           (else #f))))
      (else #f))))

(define (ws-make-resolver ws)
  (lambda (mod-parts)
    (ws-resolve-module-exports ws mod-parts)))

;; Scan workspace roots and index all Scheme files (deduplicated two-pass so cross-module imports resolve)
(define (ws-scan-roots! ws)
  (let ((seen-paths (make-hash-table 256))
        (files '())
        (scanned '()))
    (for-each
     (lambda (r)
       (for-each
        (lambda (f)
          (let ((key (or (safe-canonical-path f) f)))
            (unless (hash-ref seen-paths key #f)
              (hash-set! seen-paths key #t)
              (set! files (cons f files)))))
        (find-scheme-files-in-dir r 400)))
     (append (ws-roots ws) (ws-load-paths ws)))
    (set! files (reverse files))
    ;; Pass 1: fast index of all files & their (define-module ...) exports
    (for-each
     (lambda (f)
       (let ((uri (path->uri f)))
         (unless (hash-ref (ws-open-docs ws) uri #f)
           (let ((src (read-file-contents f)))
             (when src
               (let ((ana (analyze-guile-document uri src 'top-only)))
                 (hash-set! (ws-all-docs ws) uri ana)
                 (register-doc-module! ws uri ana)
                 (set! scanned (cons (cons uri src) scanned))))))))
     files)
    ;; Pass 2: re-analyze scanned files with workspace resolver so cross-module imports resolve
    (let ((resolver (ws-make-resolver ws)))
      (for-each
       (lambda (entry)
         (let ((uri (car entry))
               (src (cdr entry)))
           (unless (hash-ref (ws-open-docs ws) uri #f)
             (let ((ana (analyze-guile-document uri src resolver)))
               (hash-set! (ws-all-docs ws) uri ana)
               (register-doc-module! ws uri ana)))))
       (reverse scanned)))))

;; Re-analyze open documents that import a changed module so diagnostics stay fresh
(define (reanalyze-dependents! ws changed-uri mod-name)
  (when mod-name
    (let ((mkey (mod-parts->key mod-name))
          (deps '()))
      (hash-for-each
       (lambda (u ana)
         (when (not (equal? u changed-uri))
           (let loop ((imps (analysis-imports ana)))
             (when (pair? imps)
               (if (string=? (mod-parts->key (import-mod-parts (car imps))) mkey)
                   (set! deps (cons u deps))
                   (loop (cdr imps)))))))
       (ws-open-docs ws))
      (let ((resolver (ws-make-resolver ws)))
        (for-each
         (lambda (dep-uri)
           (let ((src (hash-ref (ws-open-sources ws) dep-uri #f)))
             (when src
               (let ((ana (analyze-guile-document dep-uri src resolver)))
                 (hash-set! (ws-open-docs ws) dep-uri ana)
                 (hash-set! (ws-all-docs ws) dep-uri ana)
                 (register-doc-module! ws dep-uri ana)))))
         deps)))))

(define (ws-open-document! ws uri source)
  (let ((analyzing (ws-analyzing-uris ws))
        (prev-ana (or (hash-ref (ws-open-docs ws) uri #f)
                      (hash-ref (ws-all-docs ws) uri #f))))
    (hash-set! (ws-open-sources ws) uri source)
    (let ((ana (dynamic-wind
                 (lambda () (hash-set! analyzing uri #t))
                 (lambda ()
                   (analyze-guile-document uri source (ws-make-resolver ws)))
                 (lambda () (hash-remove! analyzing uri)))))
      (hash-set! (ws-open-docs ws) uri ana)
      (hash-set! (ws-all-docs ws) uri ana)
      (register-doc-module! ws uri ana)
      ;; If exports or module name changed on an edited document, refresh open importers
      (let ((old-mname (and prev-ana (analysis-module-name prev-ana)))
            (new-mname (analysis-module-name ana))
            (old-exps (and prev-ana (analysis-exports prev-ana)))
            (new-exps (analysis-exports ana)))
        (when (and old-mname (not (equal? old-mname new-mname)))
          (reanalyze-dependents! ws uri old-mname))
        (when (and new-mname (or (not prev-ana)
                                 (not (equal? old-mname new-mname))
                                 (not (equal? old-exps new-exps))))
          (reanalyze-dependents! ws uri new-mname)))
      ana)))

(define (ws-update-document! ws uri source)
  (ws-open-document! ws uri source))

;; Index or refresh a non-open disk document without touching ws-open-docs / ws-open-sources.
;; Returns a list of affected module names whose open importers were reanalyzed.
(define (ws-index-disk-document! ws uri source)
  (let ((analyzing (ws-analyzing-uris ws))
        (prev-ana (hash-ref (ws-all-docs ws) uri #f)))
    (let ((ana (dynamic-wind
                 (lambda () (hash-set! analyzing uri #t))
                 (lambda ()
                   (analyze-guile-document uri source (ws-make-resolver ws)))
                 (lambda () (hash-remove! analyzing uri)))))
      (hash-set! (ws-all-docs ws) uri ana)
      (register-doc-module! ws uri ana)
      (let ((old-mname (and prev-ana (analysis-module-name prev-ana)))
            (new-mname (analysis-module-name ana))
            (old-exps (and prev-ana (analysis-exports prev-ana)))
            (new-exps (analysis-exports ana))
            (affected '()))
        (when (and old-mname (not (equal? old-mname new-mname)))
          (reanalyze-dependents! ws uri old-mname)
          (set! affected (cons old-mname affected)))
        (when (and new-mname (or (not prev-ana)
                                 (not (equal? old-mname new-mname))
                                 (not (equal? old-exps new-exps))))
          (reanalyze-dependents! ws uri new-mname)
          (set! affected (cons new-mname affected)))
        affected))))

(define (ws-delete-document! ws uri)
  (let* ((prev-ana (or (hash-ref (ws-open-docs ws) uri #f)
                       (hash-ref (ws-all-docs ws) uri #f)))
         (old-mname (and prev-ana (analysis-module-name prev-ana))))
    (hash-remove! (ws-open-docs ws) uri)
    (hash-remove! (ws-open-sources ws) uri)
    (hash-remove! (ws-all-docs ws) uri)
    (unregister-doc-module! ws uri)
    (ws-invalidate-neg-cache! ws)
    (when old-mname
      (reanalyze-dependents! ws uri old-mname))
    old-mname))

(define (ws-close-document! ws uri)
  (let* ((prev-ana (hash-ref (ws-open-docs ws) uri #f))
         (old-mname (and prev-ana (analysis-module-name prev-ana)))
         (old-exps (and prev-ana (analysis-exports prev-ana)))
         (affected '()))
    (hash-remove! (ws-open-docs ws) uri)
    (hash-remove! (ws-open-sources ws) uri)
    ;; Reload from disk into background index ONLY if regular file inside workspace/load paths
    (let* ((path (uri->path uri))
           (src (and path (ws-path-allowed? ws path) (read-file-contents path))))
      (if src
          (let* ((ana (analyze-guile-document uri src (ws-make-resolver ws)))
                 (new-mname (analysis-module-name ana))
                 (new-exps (analysis-exports ana)))
            (hash-set! (ws-all-docs ws) uri ana)
            (register-doc-module! ws uri ana)
            (when (and old-mname (not (equal? old-mname new-mname)))
              (reanalyze-dependents! ws uri old-mname)
              (set! affected (cons old-mname affected)))
            (when (and new-mname (or (not (equal? old-mname new-mname))
                                     (not (equal? old-exps new-exps))))
              (reanalyze-dependents! ws uri new-mname)
              (set! affected (cons new-mname affected))))
          (begin
            (hash-remove! (ws-all-docs ws) uri)
            (unregister-doc-module! ws uri)
            (when old-mname
              (reanalyze-dependents! ws uri old-mname)
              (set! affected (cons old-mname affected))))))
    affected))

(define (ws-get-analysis ws uri)
  (or (hash-ref (ws-open-docs ws) uri #f)
      (hash-ref (ws-all-docs ws) uri #f)))

;; Look up a binding by external name inside an imported module, following
;; export aliases ((orig . alias)) and transitive #:re-export chains with cycle guard.
;; When `allow-disk-load?` is #f, only inspects already-indexed docs (no disk I/O or ws-all-docs mutation).
;; Returns (cons target-uri binding) or #f
(define (ws-lookup-module-binding-rec ws mod-parts sym-name visited allow-disk-load?)
  (let* ((vkey (string-append (mod-parts->key mod-parts) "::" sym-name)))
    (if (member vkey visited)
        #f
        (let ((uri (if allow-disk-load?
                       (ws-resolve-module-uri ws mod-parts)
                       (hash-ref (ws-mod-to-uri ws) (mod-parts->key mod-parts) #f))))
          (if uri
              (let ((ana (if allow-disk-load?
                             (ws-ensure-analyzed! ws uri)
                             (ws-get-analysis ws uri))))
                (if ana
                    (let* ((aliases (analysis-export-aliases ana))
                           (internal-name (or (and aliases (hash-ref aliases sym-name #f))
                                              sym-name))
                           (b (hash-ref (analysis-top-bindings ana) internal-name #f)))
                      (if b
                          (cons uri b)
                          ;; Follow re-exported symbol from this module's imports
                          (let ((imp (hash-ref (analysis-imported-syms ana) internal-name #f)))
                            (if imp
                                (ws-lookup-module-binding-rec
                                 ws (car imp) (cdr imp) (cons vkey visited) allow-disk-load?)
                                #f))))
                    #f))
              #f)))))

(define (ws-lookup-module-binding ws mod-parts sym-name)
  (ws-lookup-module-binding-rec ws mod-parts sym-name '() #t))

(define (ws-lookup-indexed-module-binding ws mod-parts sym-name)
  (ws-lookup-module-binding-rec ws mod-parts sym-name '() #f))

(define (ws-find-all-symbols ws query)
  (let ((q (string-downcase query))
        (res '()))
    (hash-for-each
     (lambda (uri ana)
       (hash-for-each
        (lambda (name b)
          (when (or (= (string-length q) 0)
                    (string-contains (string-downcase name) q))
            (set! res (cons (cons uri b) res))))
        (analysis-top-bindings ana)))
     (ws-all-docs ws))
    res))

(define (ws-all-module-names ws)
  (let ((seen (make-hash-table 64))
        (res '()))
    (hash-for-each
     (lambda (k _u)
       (unless (hash-ref seen k #f)
         (hash-set! seen k #t)
         (set! res (cons k res))))
     (ws-mod-to-uri ws))
    ;; Common standard Guile modules
    (for-each
     (lambda (m)
       (unless (hash-ref seen m #f)
         (hash-set! seen m #t)
         (set! res (cons m res))))
     '("srfi srfi-1" "srfi srfi-4" "srfi srfi-9" "srfi srfi-11"
       "srfi srfi-13" "srfi srfi-14" "srfi srfi-19" "srfi srfi-26"
       "srfi srfi-34" "srfi srfi-35" "srfi srfi-37" "srfi srfi-39"
       "srfi srfi-60" "srfi srfi-69" "srfi srfi-88"
       "ice-9 format" "ice-9 rdelim" "ice-9 regex" "ice-9 match"
       "ice-9 optargs" "ice-9 popen" "ice-9 ftw" "ice-9 pretty-print"
       "ice-9 q" "ice-9 receive" "ice-9 and-let-star" "ice-9 getopt-long"
       "ice-9 streams" "ice-9 syncase" "oop goops"))
    (sort res string<?)))

;; ============================================================================
;; Built-in & Standard Library Definition Indexer
;; (Indexes Guile C++ primitives + Scheme core in ice-9/boot-9.scm & stdlib)
;; ============================================================================

(define (path-parent dir)
  (if (not (string? dir))
      #f
      (let* ((trimmed (strip-trailing-slashes dir))
             (idx (string-rindex trimmed #\/)))
        (cond
          ((not idx) #f)
          ((= idx 0) "/")
          (else (substring trimmed 0 idx))))))

(define (is-guile-src-dir? dir)
  (and (string? dir)
       (> (string-length dir) 0)
       (file-exists? dir)
       (or (file-exists? (join-path dir "options.cpp"))
           (file-exists? (join-path dir "vm.cpp"))
           (file-exists? (join-path dir "list.cpp")))))

(define (probe-guile-src-from-path p)
  (let loop ((cur p) (depth 0))
    (if (or (not cur) (> depth 4))
        #f
        (let ((cand-src (join-path cur "src")))
          (cond
            ((is-guile-src-dir? cur) cur)
            ((is-guile-src-dir? cand-src) cand-src)
            (else (loop (path-parent cur) (+ depth 1))))))))

(define (find-guile-src-dir ws)
  (let* ((env-src (getenv "GUILE_SRC_DIR"))
         (env-bin (getenv "GUILE_BIN"))
         (argv0 (and (pair? (command-line)) (car (command-line))))
         (lp (if (defined? '%load-path) %load-path '()))
         (seeds (append (if env-src (list env-src) '())
                        (ws-roots ws)
                        (ws-load-paths ws)
                        lp
                        (if env-bin (list env-bin) '())
                        (if argv0 (list argv0) '()))))
    (let loop ((xs seeds))
      (if (null? xs)
          #f
          (let ((hit (probe-guile-src-from-path (car xs))))
            (if hit hit (loop (cdr xs))))))))

(define (find-boot9-path ws src-dir)
  (let ((from-mod (ws-resolve-module-uri ws '("ice-9" "boot-9"))))
    (if from-mod
        (uri->path from-mod)
        (let ((repo-root (and src-dir (path-parent src-dir))))
          (if repo-root
              (let ((cands (list (join-path repo-root "share/guile/1.8/ice-9/boot-9.scm")
                                 (join-path repo-root "share/guile/2.2/ice-9/boot-9.scm")
                                 (join-path repo-root "share/guile/3.0/ice-9/boot-9.scm"))))
                (let loop ((cs cands))
                  (cond
                    ((null? cs) #f)
                    ((file-exists? (car cs)) (car cs))
                    (else (loop (cdr cs))))))
              #f)))))

;; Index stdlib Scheme file using Pass 1 AST analysis only ('top-only) so strings/comments
;; are skipped and private unexported helpers in modules are not leaked without paying Pass 2 cost.
(define (index-scm-file-builtins! path loc-map public-only?)
  (let ((src (read-file-contents path)))
    (when src
      (let* ((uri (path->uri path))
             (ana (analyze-guile-document uri src 'top-only))
             (has-mod? (and (analysis-module-name ana) #t))
             (exp-set (make-hash-table 64)))
        (for-each (lambda (e) (hash-set! exp-set e #t)) (analysis-exports ana))
        (hash-for-each
         (lambda (name b)
           (when (and (not (hash-ref loc-map name #f))
                      (or (not public-only?)
                          (not has-mod?)
                          (binding-exported? b)
                          (hash-ref exp-set name #f)))
             (hash-set! loc-map name
                        (list uri (binding-sl b) (binding-sc b) (binding-ec b)))))
         (analysis-top-bindings ana))))))

(define (list-scm-files-in-dir dir)
  (let ((res '()))
    (catch #t
      (lambda ()
        (let ((ds (opendir dir)))
          (dynamic-wind
            (lambda () #f)
            (lambda ()
              (let loop ()
                (let ((entry (readdir ds)))
                  (unless (eof-object? entry)
                    (when (string-suffix? ".scm" entry)
                      (set! res (cons (join-path dir entry) res)))
                    (loop)))))
            (lambda ()
              (catch #t (lambda () (closedir ds)) (lambda _ #f))))))
      (lambda _ #f))
    (sort res string<?)))

(define (ws-ensure-builtin-index! ws)
  (or (vector-ref ws 6)
      (let* ((loc-map (make-hash-table 1024))
             (src-dir (find-guile-src-dir ws))
             (boot9 (find-boot9-path ws src-dir))
             (stdlib-root (and boot9 (path-parent (path-parent boot9)))))
        ;; 1. Load C++20 compile-time std::source_location table exposed by guile_cpp,
        ;;    skipping nonexistent build-host paths so prebuilt release binaries fall back to stdlib .scm
        (when (defined? '%builtin-source-locations)
          (let ((file-ok-cache (make-hash-table 64)))
            (define (source-file-exists? f)
              (let ((c (hash-ref file-ok-cache f 'miss)))
                (if (not (eq? c 'miss))
                    c
                    (let ((ok (catch #t (lambda () (file-exists? f)) (lambda _ #f))))
                      (hash-set! file-ok-cache f ok)
                      ok))))
            (for-each
             (lambda (entry)
               (let ((sym (list-ref entry 0))
                     (file (list-ref entry 1))
                     (line0 (list-ref entry 2))
                     (col0 (list-ref entry 3)))
                 (when (and (string? sym) (string? file) (> (string-length file) 0)
                            (source-file-exists? file))
                   (unless (hash-ref loc-map sym #f)
                     (hash-set! loc-map sym
                                (list (path->uri file) line0 col0
                                      (+ col0 (string-index->utf16-col sym (string-length sym)))))))))
             (%builtin-source-locations))))
        ;; 2. Index Scheme core definitions in share/guile/*/ice-9/boot-9.scm (priority stdlib)
        (when (and boot9 (file-exists? boot9))
          (index-scm-file-builtins! boot9 loc-map #f))
        ;; 3. Index exported bindings in share/guile/*/{srfi,ice-9,oop}/*.scm (fallback)
        (when stdlib-root
          (for-each
           (lambda (sub)
             (let ((sdir (join-path stdlib-root sub)))
               (when (and (file-exists? sdir) (file-is-directory? sdir))
                 (for-each (lambda (f) (index-scm-file-builtins! f loc-map #t))
                           (list-scm-files-in-dir sdir)))))
           '("srfi" "ice-9" "oop")))
        (vector-set! ws 6 loc-map)
        loc-map)))

;; Look up built-in symbol definition location -> (list uri line0 col-start col-end) or #f
(define (ws-lookup-builtin-location ws sym-name)
  (let ((loc-map (ws-ensure-builtin-index! ws)))
    (hash-ref loc-map sym-name #f)))
