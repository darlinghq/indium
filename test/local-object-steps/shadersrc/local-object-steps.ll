; Copyright (C) 2026 Lubos Dolezel
;
; Kernels that address the elements and members of a local array as LLVM does, by stepping pointers. Each reads its
; inputs from %in (constant) and writes its results to %out (device); the index %i comes from the first word of
; %index, so that the arrays stay in memory.
source_filename = "local-object-steps"
target triple = "air64-apple-macosx14.0.0"

%Pair = type { float, float, <2 x float> }

declare void @llvm.memcpy.p0.p2.i64(ptr noalias nocapture writeonly, ptr addrspace(2) noalias nocapture readonly, i64, i1 immarg)
declare void @llvm.memcpy.p1.p0.i64(ptr addrspace(1) noalias nocapture writeonly, ptr noalias nocapture readonly, i64, i1 immarg)

; out[0..2] = in[0..2], copied into the local array from element i on and out again
define void @copy_span(ptr addrspace(2) %in, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %local = alloca [4 x <4 x float>], align 16
  %element = getelementptr inbounds [4 x <4 x float>], ptr %local, i64 0, i32 %i
  call void @llvm.memcpy.p0.p2.i64(ptr align 16 %element, ptr addrspace(2) align 16 %in, i64 48, i1 false)
  call void @llvm.memcpy.p1.p0.i64(ptr addrspace(1) align 16 %out, ptr align 16 %element, i64 48, i1 false)
  ret void
}

; out[0] = local[i + 1] and out[1] = local[i + 2], where local = in: a pointer to element i stepped by its first index
; and by a constant number of bytes
define void @element_steps(ptr addrspace(2) %in, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %local = alloca [4 x float], align 4
  %source = load <4 x float>, ptr addrspace(2) %in, align 16
  store <4 x float> %source, ptr %local, align 4
  %element = getelementptr inbounds [4 x float], ptr %local, i64 0, i32 %i
  %next = getelementptr inbounds float, ptr %element, i64 1
  %a = load float, ptr %next, align 4
  %after = getelementptr inbounds i8, ptr %element, i64 8
  %b = load float, ptr %after, align 4
  store float %a, ptr addrspace(1) %out, align 4
  %out1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  store float %b, ptr addrspace(1) %out1, align 4
  ret void
}

; a pointer to member 1 of element i of an array of { float, float, <2 x float> }, stepped by 16 bytes (one element)
; and by 4 bytes (the next member): out[0] = local[i + 1].b, out[1..2] = local[i].c
define void @member_steps(ptr addrspace(2) %in, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %local = alloca [3 x %Pair], align 8
  call void @llvm.memcpy.p0.p2.i64(ptr align 8 %local, ptr addrspace(2) align 16 %in, i64 48, i1 false)
  %member = getelementptr inbounds [3 x %Pair], ptr %local, i64 0, i32 %i, i32 1
  %nextMember = getelementptr inbounds i8, ptr %member, i64 16
  %a = load float, ptr %nextMember, align 4
  %vector = getelementptr inbounds i8, ptr %member, i64 4
  %c = load <2 x float>, ptr %vector, align 8
  store float %a, ptr addrspace(1) %out, align 4
  %out1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  store <2 x float> %c, ptr addrspace(1) %out1, align 4
  ret void
}

; a local array of the two buffer addresses, one picked by i: out[0] = (i ? out : in)[1] as read through the address
define void @local_addresses(ptr addrspace(2) %in, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %local = alloca [2 x ptr addrspace(2)], align 8
  store ptr addrspace(2) %in, ptr %local, align 8
  %second = getelementptr inbounds [2 x ptr addrspace(2)], ptr %local, i64 0, i64 1
  %index8 = getelementptr inbounds i8, ptr addrspace(2) %index, i64 0
  store ptr addrspace(2) %index8, ptr %second, align 8
  %slot = getelementptr inbounds [2 x ptr addrspace(2)], ptr %local, i64 0, i32 %i
  %address = load ptr addrspace(2), ptr %slot, align 8
  %word = getelementptr inbounds float, ptr addrspace(2) %address, i64 1
  %value = load float, ptr addrspace(2) %word, align 4
  store float %value, ptr addrspace(1) %out, align 4
  ret void
}

!air.kernel = !{!0, !10, !11, !12}
!0 = !{ptr @copy_span, !1, !2}
!10 = !{ptr @element_steps, !1, !2}
!11 = !{ptr @member_steps, !1, !2}
!12 = !{ptr @local_addresses, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"in"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!5 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
