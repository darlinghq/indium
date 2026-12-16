; Copyright (C) 2026 Lubos Dolezel
;
; A device address carried around a loop and used for a memory access.
source_filename = "pointer-phi"
target triple = "air64-apple-macosx10.15.0"

define void @pointer_phi(ptr addrspace(1) %buffer, ptr addrspace(2) %limit) {
entry:
  %count = load i32, ptr addrspace(2) %limit, align 4
  br label %loop

loop:
  %current = phi ptr addrspace(1) [ %buffer, %entry ], [ %next, %body ]
  %index = phi i32 [ 0, %entry ], [ %inc, %body ]
  %done = icmp eq i32 %index, %count
  br i1 %done, label %exit, label %body

body:
  %old = load volatile i32, ptr addrspace(1) %current, align 4
  %new = add i32 %old, 1
  store volatile i32 %new, ptr addrspace(1) %current, align 4
  %next = getelementptr i32, ptr addrspace(1) %current, i64 1
  %inc = add i32 %index, 1
  br label %loop

exit:
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @pointer_phi, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"buffer"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_name", !"int", !"air.arg_name", !"limit"}
