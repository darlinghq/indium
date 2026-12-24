; Copyright (C) 2026 Lubos Dolezel
;
; A visible function of the other library, which has no entry function: x + 10 + other_zero(). other_zero is a visible
; function of its own library, which a pipeline that links add_ten does not link itself.
source_filename = "add-ten"
target triple = "air64-apple-macosx14.0.0"

declare float @"other_zero.MTL_VISIBLE_FN_REF"()

define float @add_ten(float %x) {
entry:
  %z = call float @"other_zero.MTL_VISIBLE_FN_REF"()
  %y = fadd float %x, 10.0
  %r = fadd float %y, %z
  ret float %r
}
