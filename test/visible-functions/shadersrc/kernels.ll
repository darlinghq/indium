; Copyright (C) 2026 Lubos Dolezel
;
; Kernels that call visible functions: through entries of a function table (a buffer of 8-byte function addresses
; here), through the address of a visible function taken in the kernel, and directly. The visible functions are not
; in this module: twice, negate and store_sum each have a module of their own in the same library, and add_ten is in
; another library (other.ll), which a pipeline links. A direct call of a visible function the module does not define
; calls a declaration named after it with the suffix .MTL_VISIBLE_FN_REF.
source_filename = "visible-functions"
target triple = "air64-apple-macosx14.0.0"

declare float @twice(float)
declare float @negate(float)
declare float @"twice.MTL_VISIBLE_FN_REF"(float)
declare float @"add_ten.MTL_VISIBLE_FN_REF"(float)
declare void @llvm.lifetime.start.p0(i64, ptr)
declare void @llvm.lifetime.end.p0(i64, ptr)

; out[id] = table[id](id + 1)
define void @table_call(ptr addrspace(1) %table, ptr addrspace(1) %out, i32 %id) {
entry:
  %i = zext i32 %id to i64
  %slot = getelementptr inbounds i64, ptr addrspace(1) %table, i64 %i
  %f = load ptr, ptr addrspace(1) %slot, align 8
  %n = uitofp i32 %id to float
  %x = fadd float %n, 1.0
  %r = call float %f(float %x)
  %o = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i
  store float %r, ptr addrspace(1) %o, align 4
  ret void
}

; out[0] = (index[0] ? negate : twice)(3), through the address of a visible function taken here
define void @pointer_choice(ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %c = icmp ne i32 %i, 0
  %f = select i1 %c, ptr @negate, ptr @twice
  %r = call float %f(float 3.0)
  store float %r, ptr addrspace(1) %out, align 4
  ret void
}

; out[0] = twice(5), a direct call; then table[0](&out[1], 2, 3), a function that returns nothing
define void @direct_and_void(ptr addrspace(1) %table, ptr addrspace(1) %out) {
entry:
  %r = call float @"twice.MTL_VISIBLE_FN_REF"(float 5.0)
  store float %r, ptr addrspace(1) %out, align 4
  %f = load ptr, ptr addrspace(1) %table, align 8
  %o1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  call void %f(ptr addrspace(1) %o1, float 2.0, float 3.0)
  ret void
}

; out[0] = add_ten(1) + twice(1): add_ten is in the other library
define void @external_call(ptr addrspace(1) %out) {
entry:
  %a = call float @"add_ten.MTL_VISIBLE_FN_REF"(float 1.0)
  %b = call float @twice(float 1.0)
  %r = fadd float %a, %b
  store float %r, ptr addrspace(1) %out, align 4
  ret void
}

; out[id] = local[id](4), with local = { table[0], negate }: function addresses kept in a local array
define void @local_table(ptr addrspace(1) %table, ptr addrspace(1) %out, i32 %id) {
entry:
  %local = alloca [2 x ptr], align 8
  call void @llvm.lifetime.start.p0(i64 16, ptr %local)
  %t0 = load ptr, ptr addrspace(1) %table, align 8
  store ptr %t0, ptr %local, align 8
  %l1 = getelementptr inbounds [2 x ptr], ptr %local, i64 0, i64 1
  store ptr @negate, ptr %l1, align 8
  %i = zext i32 %id to i64
  %slot = getelementptr inbounds [2 x ptr], ptr %local, i64 0, i64 %i
  %f = load ptr, ptr %slot, align 8
  %r = call float %f(float 4.0)
  call void @llvm.lifetime.end.p0(i64 16, ptr %local)
  %o = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i
  store float %r, ptr addrspace(1) %o, align 4
  ret void
}

!air.kernel = !{!0, !1, !2, !3, !4}
!0 = !{ptr @table_call, !10, !11}
!1 = !{ptr @pointer_choice, !10, !12}
!2 = !{ptr @direct_and_void, !10, !13}
!3 = !{ptr @external_call, !10, !14}
!4 = !{ptr @local_table, !10, !11}
!10 = !{}
!11 = !{!20, !21, !22}
!12 = !{!23, !24}
!13 = !{!20, !21}
!14 = !{!25}
!20 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"table"}
!21 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!22 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
!23 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!24 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!25 = !{i32 0, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
