; Copyright (C) 2026 Lubos Dolezel
;
; Convert a physical device address to integers of different widths.
source_filename = "pointer-to-int"
target triple = "air64-apple-macosx10.15.0"

define void @pointer_to_int(ptr addrspace(1) %output) {
entry:
  %next = getelementptr i8, ptr addrspace(1) %output, i64 13
  %base = ptrtoint ptr addrspace(1) %output to i64
  %wide = ptrtoint ptr addrspace(1) %next to i64
  %offset = sub i64 %wide, %base
  store i64 %offset, ptr addrspace(1) %output, align 8
  %narrow = ptrtoint ptr addrspace(1) %next to i32
  %bit = ptrtoint ptr addrspace(1) %next to i1
  %low = zext i1 %bit to i32
  %mixed = xor i32 %narrow, %low
  %second = getelementptr i64, ptr addrspace(1) %output, i64 1
  store i32 %mixed, ptr addrspace(1) %second, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @pointer_to_int, !1, !2}
!1 = !{}
!2 = !{!3}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"output"}
