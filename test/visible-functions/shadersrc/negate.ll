; Copyright (C) 2026 Lubos Dolezel
;
; A visible function of its own module.
source_filename = "negate"
target triple = "air64-apple-macosx14.0.0"

define float @negate(float %x) {
entry:
  %r = fneg float %x
  ret float %r
}
