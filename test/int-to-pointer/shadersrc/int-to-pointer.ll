; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for a kernel that makes device and constant addresses from integers: thread t reads the 64-bit
; address table[t] (a buffer's gpuAddress plus an offset), turns it into a device pointer with inttoptr and copies the
; float there to out[t]. It also builds the address of in[t] from the integer of in plus 4 * t, through a 32-bit
; offset zero-extended by inttoptr's operand, and through a constant pointer, and adds both reads.
; See README.md for how this becomes int-to-pointer.metallib.

source_filename = "int-to-pointer"
target triple = "air64-apple-macosx14.0.0"

define void @int_to_pointer(ptr addrspace(1) noundef %table, ptr addrspace(1) noundef %in, ptr addrspace(1) noundef %out, i32 noundef %t) {
entry:
  %t64 = zext i32 %t to i64
  %slot = getelementptr inbounds i64, ptr addrspace(1) %table, i64 %t64
  %address = load i64, ptr addrspace(1) %slot, align 8
  %p = inttoptr i64 %address to ptr addrspace(1)
  %a = load float, ptr addrspace(1) %p, align 4
  %base = ptrtoint ptr addrspace(1) %in to i64
  %offset32 = shl i32 %t, 2
  %offset = zext i32 %offset32 to i64
  %sum = add i64 %base, %offset
  %q = inttoptr i64 %sum to ptr addrspace(2)
  %b = load float, ptr addrspace(2) %q, align 4
  %c = fadd float %a, %b
  %pout = getelementptr inbounds float, ptr addrspace(1) %out, i64 %t64
  store float %c, ptr addrspace(1) %pout, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @int_to_pointer, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"table"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"in"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!8 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"t"}
