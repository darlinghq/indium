; Copyright (C) 2026 Lubos Dolezel
;
; A visible function of its own module.
source_filename = "twice"
target triple = "air64-apple-macosx14.0.0"

define float @twice(float %x) {
entry:
  %r = fmul float %x, 2.0
  ret float %r
}
