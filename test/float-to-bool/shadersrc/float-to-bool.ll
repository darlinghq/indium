; Copyright (C) 2026 Darling Developers
;
; Hand-written AIR for the float-to-bool test: fptoui and fptosi to i1, which Iridium translates to a
; SPIR-V boolean. Each kernel reads in[id] and writes four results to out[id * 4 + k]: the scalar
; conversion of the float, of the same value as half, and the two lanes of a <2 x i1> conversion; see
; float-to-bool.cpp. See README.md for how this becomes float-to-bool.metallib.
source_filename = "float-to-bool"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

; fptoui and fptosi are only defined for in-range results, so both lanes hold the input

define void @float_to_bool_unsigned(ptr addrspace(1) noalias %out, ptr addrspace(1) noalias readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %pv = getelementptr inbounds float, ptr addrspace(1) %in, i64 %idx
  %f = load float, ptr addrspace(1) %pv, align 4
  %h = fptrunc float %f to half
  %g = fadd float %f, 0.0
  %va = insertelement <2 x float> undef, float %f, i64 0
  %vb = insertelement <2 x float> %va, float %g, i64 1
  %b0 = fptoui float %f to i1
  %b1 = fptoui half %h to i1
  %vc = fptoui <2 x float> %vb to <2 x i1>
  %b2 = extractelement <2 x i1> %vc, i64 0
  %b3 = extractelement <2 x i1> %vc, i64 1
  %r0 = zext i1 %b0 to i32
  %r1 = zext i1 %b1 to i32
  %r2 = zext i1 %b2 to i32
  %r3 = zext i1 %b3 to i32
  %base = mul i32 %id, 4
  %i0 = add i32 %base, 0
  %x0 = zext i32 %i0 to i64
  %p0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x0
  store i32 %r0, ptr addrspace(1) %p0, align 4
  %i1 = add i32 %base, 1
  %x1 = zext i32 %i1 to i64
  %p1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x1
  store i32 %r1, ptr addrspace(1) %p1, align 4
  %i2 = add i32 %base, 2
  %x2 = zext i32 %i2 to i64
  %p2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x2
  store i32 %r2, ptr addrspace(1) %p2, align 4
  %i3 = add i32 %base, 3
  %x3 = zext i32 %i3 to i64
  %p3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x3
  store i32 %r3, ptr addrspace(1) %p3, align 4
  ret void
}

; both lanes hold the input

define void @float_to_bool_signed(ptr addrspace(1) noalias %out, ptr addrspace(1) noalias readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %pv = getelementptr inbounds float, ptr addrspace(1) %in, i64 %idx
  %f = load float, ptr addrspace(1) %pv, align 4
  %h = fptrunc float %f to half
  %g = fadd float %f, 0.0
  %va = insertelement <2 x float> undef, float %f, i64 0
  %vb = insertelement <2 x float> %va, float %g, i64 1
  %b0 = fptosi float %f to i1
  %b1 = fptosi half %h to i1
  %vc = fptosi <2 x float> %vb to <2 x i1>
  %b2 = extractelement <2 x i1> %vc, i64 0
  %b3 = extractelement <2 x i1> %vc, i64 1
  %r0 = zext i1 %b0 to i32
  %r1 = zext i1 %b1 to i32
  %r2 = zext i1 %b2 to i32
  %r3 = zext i1 %b3 to i32
  %base = mul i32 %id, 4
  %i0 = add i32 %base, 0
  %x0 = zext i32 %i0 to i64
  %p0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x0
  store i32 %r0, ptr addrspace(1) %p0, align 4
  %i1 = add i32 %base, 1
  %x1 = zext i32 %i1 to i64
  %p1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x1
  store i32 %r1, ptr addrspace(1) %p1, align 4
  %i2 = add i32 %base, 2
  %x2 = zext i32 %i2 to i64
  %p2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x2
  store i32 %r2, ptr addrspace(1) %p2, align 4
  %i3 = add i32 %base, 3
  %x3 = zext i32 %i3 to i64
  %p3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %x3
  store i32 %r3, ptr addrspace(1) %p3, align 4
  ret void
}

attributes #0 = { nounwind }

!llvm.module.flags = !{!0}
!air.version = !{!1}
!air.language_version = !{!2}
!air.kernel = !{!3, !8}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 2, i32 2, i32 0}
!2 = !{!"Metal", i32 2, i32 2, i32 0}
!3 = !{ptr @float_to_bool_unsigned, !4, !5}
!4 = !{}
!5 = !{!6, !7, !10}
!6 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"int", !"air.arg_name", !"out"}
!7 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"in"}
!10 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
!8 = !{ptr @float_to_bool_signed, !4, !5}
