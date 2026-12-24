; Copyright (C) 2026 Lubos Dolezel
;
; A visible function of the other library that add_ten calls: 0.
source_filename = "other-zero"
target triple = "air64-apple-macosx14.0.0"

define float @other_zero() {
entry:
  ret float 0.0
}
