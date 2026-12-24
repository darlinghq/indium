; Copyright (C) 2026 Lubos Dolezel
;
; A kernel that reads resources bound at program scope (MSL 3.2): a device buffer, a second global bound to the
; same buffer index, a texture read by coordinate (loaded in a helper function), a sampled texture and a sampler.
; The sampled texture's global holds it in a structure of one member, which the code loads alone. A sixth global
; has a binding but is never loaded. The only argument is the output texture.
source_filename = "program-scope-bindings"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx14.0.0"

@values = addrspace(2) externally_initialized global ptr addrspace(1) undef, align 8
@first_value = addrspace(2) externally_initialized global ptr addrspace(1) undef, align 8
@source = addrspace(2) externally_initialized global ptr addrspace(1) undef, align 8
%texture_holder = type { ptr addrspace(1) }

@sampled = addrspace(2) externally_initialized global %texture_holder undef, align 8
@linear = addrspace(2) externally_initialized global ptr addrspace(2) undef, align 8
@unused = addrspace(2) externally_initialized global ptr addrspace(1) undef, align 8

declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i16>, i16)
declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32)

define float @source_green() {
entry:
  %tex = load ptr addrspace(1), ptr addrspace(2) @source, align 8
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %tex, <2 x i16> zeroinitializer, i16 0)
  %green = extractelement <4 x float> %texel, i32 1
  ret float %green
}

define void @read_program_scope(ptr addrspace(1) %out) {
entry:
  %values = load ptr addrspace(1), ptr addrspace(2) @values, align 8
  %third = getelementptr inbounds i32, ptr addrspace(1) %values, i64 2
  %x = load i32, ptr addrspace(1) %third, align 4
  %first = load ptr addrspace(1), ptr addrspace(2) @first_value, align 8
  %y = load i32, ptr addrspace(1) %first, align 4
  %green = call float @source_green()
  %tex = load ptr addrspace(1), ptr addrspace(2) @sampled, align 8
  %smp = load ptr addrspace(2), ptr addrspace(2) @linear, align 8
  %sample = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %tex, ptr addrspace(2) %smp, <2 x float> <float 5.000000e-01, float 5.000000e-01>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.000000e+00, float 0.000000e+00, i32 0)
  %sampledTexel = extractvalue { <4 x float>, i8 } %sample, 0
  %blue = extractelement <4 x float> %sampledTexel, i32 2
  %red = uitofp i32 %x to float
  %alpha = uitofp i32 %y to float
  %c0 = insertelement <4 x float> undef, float %red, i32 0
  %c1 = insertelement <4 x float> %c0, float %green, i32 1
  %c2 = insertelement <4 x float> %c1, float %blue, i32 2
  %c3 = insertelement <4 x float> %c2, float %alpha, i32 3
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %out, <2 x i32> zeroinitializer, <4 x float> %c3, i32 0)
  ret void
}

!air.kernel = !{!0}
!air.global_bindings = !{!10, !12, !14, !16, !18, !20}

!0 = !{ptr @read_program_scope, !1, !2}
!1 = !{}
!2 = !{!3}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"out"}

!10 = !{!"air.global_binding", ptr addrspace(2) @values, !11}
!11 = !{i32 -1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"values"}
!12 = !{!"air.global_binding", ptr addrspace(2) @first_value, !13}
!13 = !{i32 -1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"first_value"}
!14 = !{!"air.global_binding", ptr addrspace(2) @source, !15}
!15 = !{i32 -1, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"source"}
!16 = !{!"air.global_binding", ptr addrspace(2) @sampled, !17}
!17 = !{i32 -1, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"sampled"}
!18 = !{!"air.global_binding", ptr addrspace(2) @linear, !19}
!19 = !{i32 -1, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"linear"}
!20 = !{!"air.global_binding", ptr addrspace(2) @unused, !21}
!21 = !{i32 -1, !"air.buffer", !"air.location_index", i32 5, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"unused"}
