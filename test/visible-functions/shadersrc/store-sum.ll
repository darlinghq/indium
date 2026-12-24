; Copyright (C) 2026 Lubos Dolezel
;
; A visible function that returns nothing and writes through a device pointer: *out = a + b.
source_filename = "store-sum"
target triple = "air64-apple-macosx14.0.0"

define void @store_sum(ptr addrspace(1) %out, float %a, float %b) {
entry:
  %r = fadd float %a, %b
  store float %r, ptr addrspace(1) %out, align 4
  ret void
}
