; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for functions that take arrays of textures and samplers as arguments. See README.md.
source_filename = "resource-arrays"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

%texture = type { ptr addrspace(1) }
%layers = type { float, [2 x %texture], [3 x %texture] }

declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare { <4 x half>, i8 } @air.sample_texture_2d.v4f16(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32)
declare i32 @air.get_width_texture_2d(ptr addrspace(1), i32)
declare i1 @air.is_null_texture_2d(ptr addrspace(1))
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.lifetime.start.p0(i64, ptr)

; the texel at the centre of the first texture, of element 1, of element `index` and of the last texture
define void @sample_elements(ptr addrspace(1) %first, ptr byval([4 x ptr addrspace(1)]) %images, ptr addrspace(1) %last, ptr addrspace(2) %s, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %a = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %first, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %av = extractvalue { <4 x float>, i8 } %a, 0
  store <4 x float> %av, ptr addrspace(1) %out, align 16
  %at1 = getelementptr inbounds [4 x ptr addrspace(1)], ptr %images, i64 0, i64 1
  %image1 = load ptr addrspace(1), ptr %at1, align 8
  %b = call { <4 x half>, i8 } @air.sample_texture_2d.v4f16(ptr addrspace(1) %image1, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %bh = extractvalue { <4 x half>, i8 } %b, 0
  %bv = fpext <4 x half> %bh to <4 x float>
  %out1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 1
  store <4 x float> %bv, ptr addrspace(1) %out1, align 16
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %ati = getelementptr inbounds [4 x %texture], ptr %images, i64 0, i64 %iw, i32 0
  %imagei = load ptr addrspace(1), ptr %ati, align 8
  %c = call { <4 x half>, i8 } @air.sample_texture_2d.v4f16(ptr addrspace(1) %imagei, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %ch = extractvalue { <4 x half>, i8 } %c, 0
  %cv = fpext <4 x half> %ch to <4 x float>
  %out2 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 2
  store <4 x float> %cv, ptr addrspace(1) %out2, align 16
  %d = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %last, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %dv = extractvalue { <4 x float>, i8 } %d, 0
  %out3 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 3
  store <4 x float> %dv, ptr addrspace(1) %out3, align 16
  ret void
}

; for each element: whether a texture is bound, and otherwise its width and the red of its texel (0, 0)
define void @read_elements(ptr byval([4 x ptr addrspace(1)]) %images, ptr addrspace(1) %out) {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %next, %more ]
  %iw = zext i32 %i to i64
  %at = getelementptr inbounds [4 x ptr addrspace(1)], ptr %images, i64 0, i64 %iw
  %image = load ptr addrspace(1), ptr %at, align 8
  %null = call i1 @air.is_null_texture_2d(ptr addrspace(1) %image)
  br i1 %null, label %nothing, label %something
something:
  %width = call i32 @air.get_width_texture_2d(ptr addrspace(1) %image, i32 0)
  %widthf = uitofp i32 %width to float
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> zeroinitializer, i32 0)
  %red = extractelement <4 x float> %texel, i32 0
  %sum = fadd float %widthf, %red
  br label %more
nothing:
  br label %more
more:
  %value = phi float [ %sum, %something ], [ -1.0, %nothing ]
  %to = getelementptr inbounds float, ptr addrspace(1) %out, i64 %iw
  store float %value, ptr addrspace(1) %to, align 4
  %next = add i32 %i, 1
  %end = icmp eq i32 %next, 4
  br i1 %end, label %done, label %loop
done:
  ret void
}

; the red component of images[index] and images[30]
define void @large_elements(ptr byval([31 x ptr addrspace(1)]) %images, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %ati = getelementptr inbounds [31 x ptr addrspace(1)], ptr %images, i64 0, i64 %iw
  %imagei = load ptr addrspace(1), ptr %ati, align 8
  %a = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %imagei, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %a, ptr addrspace(1) %out, align 16
  %at30 = getelementptr inbounds [31 x ptr addrspace(1)], ptr %images, i64 0, i64 30
  %image30 = load ptr addrspace(1), ptr %at30, align 8
  %b = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %image30, <2 x i32> zeroinitializer, i32 0)
  %out1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 1
  store <4 x float> %b, ptr addrspace(1) %out1, align 16
  ret void
}

; images[index].write(color, gid)
define void @write_element(ptr byval([3 x ptr addrspace(1)]) %images, ptr addrspace(2) %color, ptr addrspace(2) %index, <2 x i32> %gid) {
entry:
  %texel = load <4 x float>, ptr addrspace(2) %color, align 16
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %at = getelementptr inbounds [3 x ptr addrspace(1)], ptr %images, i64 0, i64 %iw
  %image = load ptr addrspace(1), ptr %at, align 8
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %gid, <4 x float> %texel, i32 0)
  ret void
}

; images[2].write(color, gid)
define void @write_last(ptr byval([3 x ptr addrspace(1)]) %images, ptr addrspace(2) %color, <2 x i32> %gid) {
entry:
  %texel = load <4 x float>, ptr addrspace(2) %color, align 16
  %at = getelementptr inbounds [3 x ptr addrspace(1)], ptr %images, i64 0, i64 2
  %image = load ptr addrspace(1), ptr %at, align 8
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %gid, <4 x float> %texel, i32 0)
  ret void
}

; images[index].write(color, gid, level)
define void @write_level(ptr byval([3 x ptr addrspace(1)]) %images, ptr addrspace(2) %color, ptr addrspace(2) %index, ptr addrspace(2) %levels, <2 x i32> %gid) {
entry:
  %texel = load <4 x float>, ptr addrspace(2) %color, align 16
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %at = getelementptr inbounds [3 x ptr addrspace(1)], ptr %images, i64 0, i64 %iw
  %image = load ptr addrspace(1), ptr %at, align 8
  %level = load i32, ptr addrspace(2) %levels, align 4
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %gid, <4 x float> %texel, i32 %level)
  ret void
}

; a texel right of the edge, through samplers[index] and through samplers[1]
define void @sampler_elements(ptr addrspace(1) %image, ptr byval([2 x ptr addrspace(2)]) %samplers, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %ati = getelementptr inbounds [2 x ptr addrspace(2)], ptr %samplers, i64 0, i64 %iw
  %si = load ptr addrspace(2), ptr %ati, align 8
  %a = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %image, ptr addrspace(2) %si, <2 x float> <float 1.125, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %av = extractvalue { <4 x float>, i8 } %a, 0
  store <4 x float> %av, ptr addrspace(1) %out, align 16
  %at1 = getelementptr inbounds [2 x ptr addrspace(2)], ptr %samplers, i64 0, i64 1
  %s1 = load ptr addrspace(2), ptr %at1, align 8
  %b = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %image, ptr addrspace(2) %s1, <2 x float> <float 1.125, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %bv = extractvalue { <4 x float>, i8 } %b, 0
  %out1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 1
  store <4 x float> %bv, ptr addrspace(1) %out1, align 16
  ret void
}

; a texel right of the edge, through samplers[index] and samplers[0]
define void @large_sampler_elements(ptr addrspace(1) %image, ptr byval([16 x ptr addrspace(2)]) %samplers, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %ati = getelementptr inbounds [16 x ptr addrspace(2)], ptr %samplers, i64 0, i64 %iw
  %si = load ptr addrspace(2), ptr %ati, align 8
  %a = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %image, ptr addrspace(2) %si, <2 x float> <float 1.125, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %av = extractvalue { <4 x float>, i8 } %a, 0
  store <4 x float> %av, ptr addrspace(1) %out, align 16
  %at0 = getelementptr inbounds [16 x ptr addrspace(2)], ptr %samplers, i64 0, i64 0
  %s0 = load ptr addrspace(2), ptr %at0, align 8
  %b = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %image, ptr addrspace(2) %s0, <2 x float> <float 1.125, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %bv = extractvalue { <4 x float>, i8 } %b, 0
  %out1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 1
  store <4 x float> %bv, ptr addrspace(1) %out1, align 16
  ret void
}

; what a helper function leaves behind that takes a structure { float scale; array<texture2d<float>, 2> a; array<texture2d<float>, 3> b; }
; by value: the arrays are copied into a local variable, and the elements read back from it, one of them as an integer
define void @copied_elements(ptr byval([2 x ptr addrspace(1)]) %a, ptr byval([3 x ptr addrspace(1)]) %b, ptr addrspace(2) %s, ptr addrspace(2) %index, ptr addrspace(1) %out) {
entry:
  %layers = alloca %layers, align 8
  call void @llvm.lifetime.start.p0(i64 48, ptr %layers)
  %scale = getelementptr inbounds %layers, ptr %layers, i64 0, i32 0
  store float 5.0e-01, ptr %scale, align 8
  %toa = getelementptr inbounds %layers, ptr %layers, i64 0, i32 1
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %toa, ptr align 8 %a, i64 16, i1 false)
  %tob = getelementptr inbounds %layers, ptr %layers, i64 0, i32 2
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %tob, ptr align 8 %b, i64 24, i1 false)
  %i = load i32, ptr addrspace(2) %index, align 4
  %iw = zext i32 %i to i64
  %atb = getelementptr inbounds %layers, ptr %layers, i64 0, i32 2, i64 %iw
  %number = load i64, ptr %atb, align 8
  %imageb = inttoptr i64 %number to ptr addrspace(1)
  %x = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %imageb, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %xv = extractvalue { <4 x float>, i8 } %x, 0
  %k = load float, ptr %scale, align 8
  %k0 = insertelement <4 x float> undef, float %k, i32 0
  %k4 = shufflevector <4 x float> %k0, <4 x float> undef, <4 x i32> zeroinitializer
  %xs = fmul <4 x float> %xv, %k4
  store <4 x float> %xs, ptr addrspace(1) %out, align 16
  %ata = getelementptr inbounds %layers, ptr %layers, i64 0, i32 1, i64 1, i32 0
  %imagea = load ptr addrspace(1), ptr %ata, align 8
  %y = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %imagea, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %yv = extractvalue { <4 x float>, i8 } %y, 0
  %out1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 1
  store <4 x float> %yv, ptr addrspace(1) %out1, align 16
  ret void
}

; a triangle that covers the target: (-1, -1), (3, -1), (-1, 3)
define <4 x float> @cover(i32 %vid) {
entry:
  %is1 = icmp eq i32 %vid, 1
  %is2 = icmp eq i32 %vid, 2
  %x = select i1 %is1, float 3.000000e+00, float -1.000000e+00
  %y = select i1 %is2, float 3.000000e+00, float -1.000000e+00
  %p0 = insertelement <4 x float> <float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  ret <4 x float> %p1
}

; the covering triangle, with a one-element texture array used in the vertex stage
define <4 x float> @cover_array(i32 %vid, ptr byval([1 x ptr addrspace(1)]) %images) {
entry:
  %at = getelementptr inbounds [1 x ptr addrspace(1)], ptr %images, i64 0, i64 0
  %image = load ptr addrspace(1), ptr %at, align 8
  %width = call i32 @air.get_width_texture_2d(ptr addrspace(1) %image, i32 0)
  %widthf = uitofp i32 %width to float
  %shift = fmul float %widthf, 9.765625e-04
  %is1 = icmp eq i32 %vid, 1
  %is2 = icmp eq i32 %vid, 2
  %x0 = select i1 %is1, float 3.000000e+00, float -1.000000e+00
  %x = fadd float %x0, %shift
  %y = select i1 %is2, float 3.000000e+00, float -1.000000e+00
  %p0 = insertelement <4 x float> <float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  ret <4 x float> %p1
}

; images[uint(position.x) % 4], another element for each column of pixels
define <4 x float> @columns(<4 x float> %position, ptr byval([4 x ptr addrspace(1)]) %images, ptr addrspace(2) %s) {
entry:
  %x = extractelement <4 x float> %position, i32 0
  %column = fptoui float %x to i32
  %i = and i32 %column, 3
  %iw = zext i32 %i to i64
  %at = getelementptr inbounds [4 x ptr addrspace(1)], ptr %images, i64 0, i64 %iw
  %image = load ptr addrspace(1), ptr %at, align 8
  %a = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %image, ptr addrspace(2) %s, <2 x float> <float 0.5, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
  %av = extractvalue { <4 x float>, i8 } %a, 0
  ret <4 x float> %av
}

!air.kernel = !{!0, !10, !20, !25, !30, !35, !40, !62, !67}
!air.vertex = !{!50, !72}
!air.fragment = !{!55}

!0 = !{ptr @sample_elements, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6, !7, !8}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"first"}
!4 = !{i32 1, !"air.texture", !"air.location_index", i32 2, i32 4, !"air.sample", !"air.arg_type_name", !"array<texture2d<half, sample>, 4>", !"air.arg_name", !"images"}
!5 = !{i32 2, !"air.texture", !"air.location_index", i32 6, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"last"}
!6 = !{i32 3, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s"}
!7 = !{i32 4, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!8 = !{i32 5, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}

!10 = !{ptr @read_elements, !1, !11}
!11 = !{!12, !13}
!12 = !{i32 0, !"air.texture", !"air.location_index", i32 1, i32 4, !"air.read", !"air.arg_type_name", !"array<texture2d<float, read>, 4>", !"air.arg_name", !"images"}
!13 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}

!20 = !{ptr @write_element, !1, !21}
!21 = !{!22, !23, !24, !48}
!22 = !{i32 0, !"air.texture", !"air.location_index", i32 30, i32 3, !"air.write", !"air.arg_type_name", !"array<texture2d<float, write>, 3>", !"air.arg_name", !"images"}
!23 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!24 = !{i32 2, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!48 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}

!25 = !{ptr @write_last, !1, !26}
!26 = !{!22, !23, !27}
!27 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}

!30 = !{ptr @write_level, !1, !31}
!31 = !{!22, !23, !24, !32, !33}
!32 = !{i32 3, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"level"}
!33 = !{i32 4, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}

!35 = !{ptr @sampler_elements, !1, !36}
!36 = !{!3, !37, !38, !39}
!37 = !{i32 1, !"air.sampler", !"air.location_index", i32 1, i32 2, !"air.arg_type_name", !"array<sampler, 2>", !"air.arg_name", !"samplers"}
!38 = !{i32 2, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!39 = !{i32 3, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}

!40 = !{ptr @copied_elements, !1, !41}
!41 = !{!42, !43, !44, !45, !46}
!42 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 2, !"air.sample", !"air.arg_type_name", !"array<texture2d<float, sample>, 2>", !"air.arg_name", !"a"}
!43 = !{i32 1, !"air.texture", !"air.location_index", i32 2, i32 3, !"air.sample", !"air.arg_type_name", !"array<texture2d<float, sample>, 3>", !"air.arg_name", !"b"}
!44 = !{i32 2, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s"}
!45 = !{i32 3, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!46 = !{i32 4, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}

!50 = !{ptr @cover, !51, !53}
!51 = !{!52}
!52 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!53 = !{!54}
!54 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}

!55 = !{ptr @columns, !56, !58}
!56 = !{!57}
!57 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!58 = !{!59, !60, !61}
!59 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!60 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 4, !"air.sample", !"air.arg_type_name", !"array<texture2d<float, sample>, 4>", !"air.arg_name", !"images"}
!61 = !{i32 2, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s"}

!62 = !{ptr @large_elements, !1, !63}
!63 = !{!64, !65, !66}
!64 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 31, !"air.read", !"air.arg_type_name", !"array<texture2d<float, read>, 31>", !"air.arg_name", !"images"}
!65 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!66 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}

!67 = !{ptr @large_sampler_elements, !1, !68}
!68 = !{!3, !69, !65, !66}
!69 = !{i32 1, !"air.sampler", !"air.location_index", i32 0, i32 16, !"air.arg_type_name", !"array<sampler, 16>", !"air.arg_name", !"samplers"}

!72 = !{ptr @cover_array, !51, !73}
!73 = !{!54, !74}
!74 = !{i32 1, !"air.texture", !"air.location_index", i32 7, i32 1, !"air.read", !"air.arg_type_name", !"array<texture2d<float, read>, 1>", !"air.arg_name", !"images"}
