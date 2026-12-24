; Copyright (C) 2026 Lubos Dolezel
;
; Calls a function declared as an undefined weak symbol without testing its address: no library defines it, so the
; call would be through a null address.
; refused: without testing that it is defined

source_filename = "unguarded-call"
target triple = "air64-apple-macosx14.0.0"

declare extern_weak i64 @example.optional_load.i64.p1(ptr addrspace(1)) section "air.externally_defined"

define void @unguarded_call(ptr addrspace(1) noundef %in, ptr addrspace(1) noundef %out) {
entry:
  %called = call i64 @example.optional_load.i64.p1(ptr addrspace(1) %in)
  store i64 %called, ptr addrspace(1) %out, align 8
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @unguarded_call, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"out"}
