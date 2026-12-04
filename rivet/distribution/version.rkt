#lang racket/base

(require (prefix-in keel: keel/semver)
         (prefix-in wb: waybill/channel))

(provide version?
         version-compare
         version<?
         version<=?
         version=?
         version>=?
         version>?
         valid-channel?
         channel-accepts-version?)

;; Keep Rivet's public names and argument errors; Keel owns precedence.
(define (version? value) (keel:semver? value))

(define (version-compare a b)
  (unless (version? a)
    (raise-argument-error 'version-compare "SemVer 2.0 version string" a))
  (unless (version? b)
    (raise-argument-error 'version-compare "SemVer 2.0 version string" b))
  (keel:semver-compare a b))

(define (version<? a b) (= -1 (version-compare a b)))
(define (version<=? a b) (not (= 1 (version-compare a b))))
(define (version=? a b) (zero? (version-compare a b)))
(define (version>=? a b) (not (= -1 (version-compare a b))))
(define (version>? a b) (= 1 (version-compare a b)))

;; Preserve the legacy memq return value for callers, not just a boolean.
(define (valid-channel? value)
  (and (wb:valid-update-channel? value) (memq value '(stable beta dev))))

(define channel-accepts-version? wb:channel-accepts-version?)
