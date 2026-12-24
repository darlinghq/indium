; Copyright (C) 2026 Lubos Dolezel
;
; Calls mtl.force_not_checked.load.i32.p1 declared as returning an i64: the name and the type disagree, so it is not
; treated as a load and stays an undefined function, called without a test.
; refused: mtl.force_not_checked.load.i32.p1

source_filename = "mismatched-type"
target triple = "air64-apple-macosx14.0.0"

declare extern_weak i64 @mtl.force_not_checked.load.i32.p1(ptr addrspace(1)) section "air.externally_defined"

define void @mismatched_type(ptr addrspace(1) noundef %in, ptr addrspace(1) noundef %out) {
entry:
  %v = call i64 @mtl.force_not_checked.load.i32.p1(ptr addrspace(1) %in)
  store i64 %v, ptr addrspace(1) %out, align 8
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @mismatched_type, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"out"}
