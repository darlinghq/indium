; Copyright (C) 2026 Lubos Dolezel
;
; Kernels that choose which texture (or local array) to read when they run. The textures are read_write ones, read
; at (0, 0) of level 0; %a and %b are bound and %unbound is not. The choice %i is the first word of %index. Each
; kernel writes floats to %out.
source_filename = "texture-choice"
target triple = "air64-apple-macosx14.0.0"

declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)
declare i32 @air.get_width_texture_2d(ptr addrspace(1), i32)
declare i1 @air.is_null_texture_2d(ptr addrspace(1))
declare ptr addrspace(1) @air.get_null_texture_2d()

; out[0..3] = (i ? b : a)[0, 0], chosen with a select
define void @select_texture(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(1) %unbound, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %c = icmp ne i32 %i, 0
  %t = select i1 %c, ptr addrspace(1) %b, ptr addrspace(1) %a
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  ret void
}

; the same chosen by branches that meet in a phi, and the width of the chosen texture in out[4]
define void @phi_texture(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(1) %unbound, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %c = icmp ne i32 %i, 0
  br i1 %c, label %useB, label %join

useB:
  br label %join

join:
  %t = phi ptr addrspace(1) [ %b, %useB ], [ %a, %entry ]
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  %width = call i32 @air.get_width_texture_2d(ptr addrspace(1) %t, i32 0)
  %w = uitofp i32 %width to float
  %out4 = getelementptr inbounds float, ptr addrspace(1) %out, i64 4
  store float %w, ptr addrspace(1) %out4, align 4
  ret void
}

; out[0] = is_null_texture(i ? a : null texture), out[1] = is_null_texture(unbound), out[2] = is_null_texture(a),
; out[3..6] = what reading the null texture or a gives
define void @null_texture(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(1) %unbound, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %c = icmp ne i32 %i, 0
  %null = call ptr addrspace(1) @air.get_null_texture_2d()
  %t = select i1 %c, ptr addrspace(1) %a, ptr addrspace(1) %null
  %n0 = call i1 @air.is_null_texture_2d(ptr addrspace(1) %t)
  %n1 = call i1 @air.is_null_texture_2d(ptr addrspace(1) %unbound)
  %n2 = call i1 @air.is_null_texture_2d(ptr addrspace(1) %a)
  %f0 = uitofp i1 %n0 to float
  %f1 = uitofp i1 %n1 to float
  %f2 = uitofp i1 %n2 to float
  store float %f0, ptr addrspace(1) %out, align 4
  %out1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  store float %f1, ptr addrspace(1) %out1, align 4
  %out2 = getelementptr inbounds float, ptr addrspace(1) %out, i64 2
  store float %f2, ptr addrspace(1) %out2, align 4
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  %out3 = getelementptr inbounds float, ptr addrspace(1) %out, i64 3
  store <4 x float> %texel, ptr addrspace(1) %out3, align 4
  ret void
}

; two local arrays, one picked by branches that meet in a phi of pointers to their elements, and one by a select:
; out[0] = (i ? second : first)[1] (the phi), out[1] = (i ? first : second)[2] (the select)
define void @local_choice(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(1) %unbound, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %first = alloca [4 x float], align 4
  %second = alloca [4 x float], align 4
  store <4 x float> <float 1.0, float 2.0, float 3.0, float 4.0>, ptr %first, align 4
  store <4 x float> <float 5.0, float 6.0, float 7.0, float 8.0>, ptr %second, align 4
  %c = icmp ne i32 %i, 0
  %j = and i32 %i, 1
  br i1 %c, label %useSecond, label %useFirst

useSecond:
  %e2 = getelementptr inbounds [4 x float], ptr %second, i64 0, i32 %j
  br label %join

useFirst:
  %e1 = getelementptr inbounds [4 x float], ptr %first, i64 0, i32 1
  br label %join

join:
  %p = phi ptr [ %e2, %useSecond ], [ %e1, %useFirst ]
  %v = load float, ptr %p, align 4
  store float %v, ptr addrspace(1) %out, align 4
  %s = select i1 %c, ptr %first, ptr %second
  %k = add i32 %j, 1
  %e = getelementptr inbounds [4 x float], ptr %s, i64 0, i32 %k
  %w = load float, ptr %e, align 4
  %out1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  store float %w, ptr addrspace(1) %out1, align 4
  ret void
}

!air.kernel = !{!0, !10, !11, !12}
!0 = !{ptr @select_texture, !1, !2}
!10 = !{ptr @phi_texture, !1, !2}
!11 = !{ptr @null_texture, !1, !2}
!12 = !{ptr @local_choice, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6, !7}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"a"}
!4 = !{i32 1, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"b"}
!5 = !{i32 2, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"unbound"}
!6 = !{i32 3, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!7 = !{i32 4, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
