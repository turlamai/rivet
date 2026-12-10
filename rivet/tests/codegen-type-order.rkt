#lang racket/base

(require rackunit
         racket/file
         racket/path
         racket/string
         racket/runtime-path
         "../../rivet-cli/codegen.rkt"
         "../../rivet-cli/project.rkt"
         "../../rivet-cli/scaffold.rkt")

(define temp-root (make-temporary-file "rivet-codegen-order-~a" 'directory))
(define-runtime-path schema-fixture "fixtures/schema-matrix-backend.rkt")

(define (match-position rx text)
  (define matches (regexp-match-positions rx text))
  (and matches (caar matches)))

(define (check-before earlier-rx later-rx text)
  (define earlier (match-position earlier-rx text))
  (define later (match-position later-rx text))
  (check-not-false earlier)
  (check-not-false later)
  (check-true (< earlier later)))

(dynamic-wind
  void
  (lambda ()
    (define project-root (create-project! "order" temp-root))
    (copy-file schema-fixture
               (build-path project-root "app" "backend.rkt")
               #t)
    (define project (load-project project-root))
    (define enabled
      (rivet-project (rivet-project-root project)
                     (hash-set (rivet-project-config project) 'cpp-state-keys #t)))
    (generate-clients! enabled)
    (define cpp
      (file->string (build-path project-root "windows" "GeneratedBackend.hpp")))

    ;; C++ requires a helper to be declared before another inline helper calls
    ;; it. Inner container helpers therefore must precede their outer types.
    (check-before #rx"rivet::Value encode__Optional_String_"
                  #rx"rivet::Value encode__List_Optional_String_"
                  cpp)
    (check-before #rx"rivet::Value encode__List_Int64_"
                  #rx"rivet::Value encode__Optional_List_Int64_"
                  cpp)
    (check-before #rx"decode__Optional_String_"
                  #rx"decode__List_Optional_String_"
                  cpp)
    (check-before #rx"decode__List_Int64_"
                  #rx"decode__Optional_List_Int64_"
                  cpp)
    ;; All state accessors reuse the already ordered codec helpers.
    (for ([path (in-list (list (project-path project "windows" "GeneratedBackend.hpp")
                               (project-path project "linux" "GeneratedBackend.hpp")))])
      (define generated (file->string path))
      (for ([entry (in-list
                    '(("std::int64_t" "counter" "counter" "Int64")
                      ("std::string" "text_state" "text-state" "String")
                      ("bool" "bool_state" "bool-state" "Bool")
                      ("rivet::Bytes" "bytes_state" "bytes-state" "Bytes")
                      ("rivet::Value" "any_state" "any-state" "Any")
                      ("std::vector<std::string>" "string_list_state" "string-list-state" "_List_String_")
                      ("std::optional<std::string>" "optional_string_state" "optional-string-state" "_Optional_String_")
                      ("std::vector<std::optional<std::string>>" "nested_list_state" "nested-list-state" "_List_Optional_String_")
                      ("std::optional<std::vector<std::int64_t>>" "optional_list_state" "optional-list-state" "_Optional_List_Int64_")
                      ("AccessLevel" "access_state" "access-state" "AccessLevel")
                      ("MatrixUser" "current_user" "current-user" "MatrixUser")))])
        (define type (list-ref entry 0))
        (define native-name (list-ref entry 1))
        (define wire-name (list-ref entry 2))
        (define codec (list-ref entry 3))
        (check-true
         (string-contains?
          generated
          (format "inline rivet::StateKey<~a> state_key_~a() { return {\"~a\", detail::encode_~a, detail::decode_~a}; }"
                  type native-name wire-name codec codec)))
        (check-before (regexp (regexp-quote (string-append "decode_" codec "(")))
                      (regexp (regexp-quote (string-append "state_key_" native-name "(")))
                      generated))))
  (lambda ()
    (when (directory-exists? temp-root)
      (delete-directory/files temp-root))))
