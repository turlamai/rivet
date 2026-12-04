#lang racket/base

(require (prefix-in wb: waybill/packaging/linux-metadata)
         racket/file
         racket/format
         racket/path
         racket/string
         "project.rkt")

;; Shared naming, metadata, and staging pieces for the native Linux package
;; formats (deb, rpm, AppImage). Kept free of external-tool invocations so the
;; packager, installer, verifier, and tests agree on one layout without a
;; require cycle.

(provide deb-package-name
         deb-architecture
         rpm-package-name
         rpm-architecture
         appimage-architecture
         write-desktop-entry!
         stage-native-icon!
         installed-share-root)

;; deb package names are lower-case [a-z0-9][a-z0-9+.-]*; project names may
;; contain capitals or underscores, so fold them per convention. The install
;; path (/opt/<name>) keeps the project spelling.
(define (deb-package-name project)
  (wb:rivet-deb-package-name (project-name project)))

;; Preserve legacy fallback on architectures outside the supported set.
(define (deb-architecture)
  (case (system-type 'arch)
    [(x86_64 amd64 aarch64 arm64) (wb:deb-architecture)]
    [else "amd64"]))

(define (rpm-package-name project)
  (wb:rivet-rpm-package-name (project-name project)))

(define (rpm-architecture)
  (case (system-type 'arch)
    [(x86_64 amd64 aarch64 arm64) (wb:rpm-architecture)]
    [else "x86_64"]))

(define (appimage-architecture)
  (case (system-type 'arch)
    [(x86_64 amd64 aarch64 arm64) (wb:appimage-architecture)]
    [else "x86_64"]))

;; Installed payload layout shared by deb and rpm: the verified tar.gz
;; package directory lands under /opt/<name>, icons under the legacy
;; /usr/share/pixmaps root (size-independent, honored by every desktop
;; environment), and the desktop entry under /usr/share/applications.
(define (installed-share-root)
  "usr/share")

;; Native installers execute from /opt; Flatpak supplies its own command and
;; icon identity because the sandbox mounts the payload elsewhere.
(define (write-desktop-entry! project destination
                              #:exec [exec #f]
                              #:icon-name [icon-name #f])
  (define name (project-name project))
  (define display-name (project-display-name project))
  (define executable (project-linux-binary-name project))
  (define command (or exec (format "/opt/~a/~a" name executable)))
  (make-parent-directory* destination)
  (call-with-output-file destination
    #:exists 'truncate/replace
    (lambda (out)
      (define (entry key value)
        (fprintf out "~a=~a\n" key value))
      (display "[Desktop Entry]\n" out)
      (entry "Type" "Application")
      (entry "Version" "1.0")
      (entry "Name" display-name)
      (entry "Exec" command)
      (entry "TryExec" command)
      (entry "Terminal" "false")
      (entry "Categories" "Utility;")
      (cond
        [icon-name (entry "Icon" icon-name)]
        [(project-linux-icon project) (entry "Icon" name)]
        [else
         (eprintf
          "rivet: warning: no `linux-icon` declared in rivet.rktd — the Linux desktop entry will ship without an icon\n")]))))

(define (stage-native-icon! project destination)
  ;; Returns #t when an icon was staged. Sized hicolor themes are not used
  ;; because the source PNG resolution is not known here; pixmaps covers all.
  (define icon (project-linux-icon project))
  (cond
    [icon
     (make-parent-directory* destination)
     (copy-file (project-path project icon) destination #t)
     #t]
    [else #f]))

(module+ test-support
  (provide write-desktop-entry!
           stage-native-icon!
           deb-package-name
           deb-architecture
           rpm-package-name
           rpm-architecture
           appimage-architecture))
