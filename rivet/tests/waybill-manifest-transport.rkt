#lang racket/base

(require rackunit
         racket/file
         racket/system
         racket/port
         openssl
         json
         (only-in waybill exn:fail:waybill:transfer? exn:fail:waybill:transfer-reason)
         "../distribution.rkt"
         (prefix-in pure: "../distribution/crypto-pure.rkt"))

;; Use a fixture key, not publisher credentials. The real HTTPS path uses
;; explicit request-local trust; no machine trust-store changes are needed.
(define cli (find-executable-path "openssl"))
(when cli
  (define root (make-temporary-file "rivet-manifest-tls-~a" 'directory))
  (define owner (make-custodian))
  (dynamic-wind
    void
    (lambda ()
      (define cert (build-path root "server.pem"))
      (define key (build-path root "server.key"))
      (unless (system* cli "req" "-x509" "-newkey" "rsa:2048" "-nodes"
                       "-keyout" key "-out" cert "-subj" "/CN=localhost" "-days" "1")
        (error 'manifest-tls "certificate generation failed"))
      (define private (pure:pure-ed25519-key 'private (make-bytes 32 23)))
      (define public (pure:public-key private))
      (define manifest
        (update-manifest "dev.rivet.test" "1.2.0" 12 'stable
                         "2026-09-28T00:00:00Z" "1.0.0" "1.1.0"
                         #t 100
                         (list (update-artifact 'windows 'x64
                                                "https://updates.example/app.msi"
                                                (make-string 64 #\a) 4 'msi '() #f))))
      (define signed-out (open-output-bytes))
      (write-signed-manifest manifest private "fixture-key" signed-out)
      (define signed (get-output-bytes signed-out))
      (define wrapper (read-json (open-input-bytes signed)))
      (define tampered
        (jsexpr->bytes
         (hash-set wrapper 'payload
                   (bytes->base64-string
                    (bytes-append (base64-string->bytes (hash-ref wrapper 'payload)) #" ")))))
      (define ctx (ssl-make-server-context 'auto))
      (ssl-load-certificate-chain! ctx cert)
      (ssl-load-private-key! ctx key)
      (define listener
        (parameterize ([current-custodian owner])
          (ssl-listen 0 4 #t "127.0.0.1" ctx)))
      (define-values (_host port _remote-host _remote-port) (ssl-addresses listener #t))
      (define requests (make-hash))
      (define (respond out body)
        (fprintf out "HTTP/1.1 200 OK\r\nContent-Length: ~a\r\nConnection: close\r\n\r\n"
                 (bytes-length body))
        (write-bytes body out))
      (parameterize ([current-custodian owner])
        (thread
         (lambda ()
           (let loop ()
             (with-handlers ([exn:fail? void])
               (define-values (in out) (ssl-accept listener))
               (dynamic-wind
                 void
                 (lambda ()
                   (define request (read-bytes-line in 'any))
                   (let read-headers ()
                     (define line (read-bytes-line in 'any))
                     (unless (or (eof-object? line) (equal? line #"")) (read-headers)))
                   (define match (and (bytes? request) (regexp-match #rx#"^GET ([^ ]+) " request)))
                   (define route (if match (cadr match) #"unknown"))
                   (hash-update! requests route add1 0)
                   (cond
                     [(equal? route #"/retry")
                      (if (= (hash-ref requests route) 1)
                          (write-bytes #"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" out)
                          (respond out signed))]
                     [(equal? route #"/tampered") (respond out tampered)]
                     [(equal? route #"/downgrade")
                      (write-bytes #"HTTP/1.1 302 Found\r\nLocation: http://localhost/manifest\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" out)]
                     [(equal? route #"/missing")
                      (write-bytes #"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" out)]
                     [else (respond out signed)])
                   (flush-output out))
                 (lambda () (close-output-port out) (close-input-port in))))
             (loop)))))
      (define (fetch route #:maximum [maximum 65536] #:key-id [key-id "fixture-key"])
        (fetch-update-manifest (format "https://localhost:~a~a" port route) public
                               #:key-id key-id #:maximum-bytes maximum
                               #:connect-timeout-seconds 5 #:idle-timeout-seconds 5
                               #:trusted-ca-file cert))
      (define ((transfer-reason reason) e)
        (and (exn:fail:waybill:transfer? e)
             (eq? (exn:fail:waybill:transfer-reason e) reason)))
      (check-equal? (update-manifest-version (fetch "/retry")) "1.2.0")
      (check-equal? (hash-ref requests #"/retry") 2)
      (check-exn #rx"signature verification failed" (lambda () (fetch "/tampered")))
      (check-equal? (hash-ref requests #"/tampered") 1)
      (check-exn #rx"unexpected key" (lambda () (fetch "/wrong-key" #:key-id "other")))
      (check-equal? (hash-ref requests #"/wrong-key") 1)
      (check-exn (transfer-reason 'url-policy) (lambda () (fetch "/downgrade")))
      (check-equal? (hash-ref requests #"/downgrade") 1)
      (check-exn (transfer-reason 'http-status) (lambda () (fetch "/missing")))
      (check-equal? (hash-ref requests #"/missing") 1)
      (check-exn (transfer-reason 'byte-limit) (lambda () (fetch "/limited" #:maximum 1)))
      (check-equal? (hash-ref requests #"/limited") 1))
    (lambda ()
      (custodian-shutdown-all owner)
      (delete-directory/files root))))
