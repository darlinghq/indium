; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for a kernel that calls mtl.force_not_checked.load.<type>.p<N>, declared extern_weak in the
; air.externally_defined section, without testing that it is defined. Thread t writes
;   out64[t] = load.i64.p1(&in64[t]), outf[t] = load.f32.p2(&cf[t]) (a constant buffer),
;   outv[t] = load.v2f32.p1(&inv[t]), and flags[t] = (address of load.i64.p1 != null).
; See README.md for how this becomes force-not-checked-load.metallib.

source_filename = "force-not-checked-load"
target triple = "air64-apple-macosx14.0.0"

declare extern_weak i64 @mtl.force_not_checked.load.i64.p1(ptr addrspace(1)) section "air.externally_defined"
declare extern_weak float @mtl.force_not_checked.load.f32.p2(ptr addrspace(2)) section "air.externally_defined"
declare extern_weak <2 x float> @mtl.force_not_checked.load.v2f32.p1(ptr addrspace(1)) section "air.externally_defined"

define void @force_not_checked(ptr addrspace(1) noundef %in64, ptr addrspace(2) noundef %cf, ptr addrspace(1) noundef %inv, ptr addrspace(1) noundef %out64, ptr addrspace(1) noundef %outf, ptr addrspace(1) noundef %outv, ptr addrspace(1) noundef %flags, i32 noundef %t) {
entry:
  %t64 = zext i32 %t to i64
  %p64 = getelementptr inbounds i64, ptr addrspace(1) %in64, i64 %t64
  %v64 = call i64 @mtl.force_not_checked.load.i64.p1(ptr addrspace(1) %p64)
  %q64 = getelementptr inbounds i64, ptr addrspace(1) %out64, i64 %t64
  store i64 %v64, ptr addrspace(1) %q64, align 8
  %pf = getelementptr inbounds float, ptr addrspace(2) %cf, i64 %t64
  %vf = call float @mtl.force_not_checked.load.f32.p2(ptr addrspace(2) %pf)
  %qf = getelementptr inbounds float, ptr addrspace(1) %outf, i64 %t64
  store float %vf, ptr addrspace(1) %qf, align 4
  %pv = getelementptr inbounds <2 x float>, ptr addrspace(1) %inv, i64 %t64
  %vv = call <2 x float> @mtl.force_not_checked.load.v2f32.p1(ptr addrspace(1) %pv)
  %qv = getelementptr inbounds <2 x float>, ptr addrspace(1) %outv, i64 %t64
  store <2 x float> %vv, ptr addrspace(1) %qv, align 8
  %defined = icmp ne ptr @mtl.force_not_checked.load.i64.p1, null
  %flag = zext i1 %defined to i32
  %qflag = getelementptr inbounds i32, ptr addrspace(1) %flags, i64 %t64
  store i32 %flag, ptr addrspace(1) %qflag, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @force_not_checked, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10, !11, !12}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"in64"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"cf"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"float2", !"air.arg_name", !"inv"}
!8 = !{i32 3, !"air.buffer", !"air.location_index", i32 3, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"out64"}
!9 = !{i32 4, !"air.buffer", !"air.location_index", i32 4, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"outf"}
!10 = !{i32 5, !"air.buffer", !"air.location_index", i32 5, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"float2", !"air.arg_name", !"outv"}
!11 = !{i32 6, !"air.buffer", !"air.location_index", i32 6, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"flags"}
!12 = !{i32 7, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"t"}
