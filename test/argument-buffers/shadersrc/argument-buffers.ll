; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for a kernel that takes an argument buffer (air.indirect_buffer), in the form Metal's compiler gives
; MSL such as:
;
;   struct Inner { float k; device float* p; };
;   struct Nested { texture2d<float, access::write> w [[id(0)]]; };
;   struct Args {
;     float scale [[id(0)]];                         // offset 0
;     device float* data [[id(1)]];                  // offset 8
;     texture2d<float> tex [[id(2)]];                // offset 16
;     sampler smp [[id(3)]];                         // offset 24
;     Inner inner [[id(4)]];                         // offset 32
;     array<texture2d<float>, 3> texs [[id(6)]];     // offset 48, one ID every 8 bytes
;     uint count [[id(9)]];                          // offset 72
;     constant Nested* nested [[id(10)]];            // offset 80
;     texture2d<float> none [[id(11)]];              // offset 88, left nil
;   };
;   kernel void argument_buffers(constant Args& args [[buffer(0)]], device float* out [[buffer(1)]], uint t [[thread_position_in_grid]]);
;
; Thread t writes four floats to out[4t]:
;   0  args.data[t] * args.scale + args.inner.k + args.inner.p[0]
;   1  args.tex.sample(args.smp, float2(0.5)).x
;   2  args.texs[t % 3].read(uint2(0, 0)).y
;   3  args.count + (is_null_texture(args.none) ? 1000 : 0) + (is_null_texture(args.tex) ? 1000000 : 0)
; and args.nested->w.write(float4(t, 2t, 0, 1), uint2(t, 0)).
; See README.md for how this becomes argument-buffers.metallib.

source_filename = "argument-buffers"
target triple = "air64-apple-macosx14.0.0"

%struct.Args = type <{ float, [4 x i8], ptr addrspace(1), ptr addrspace(1), ptr addrspace(2), %struct.Inner, [3 x ptr addrspace(1)], i32, [4 x i8], ptr addrspace(2), ptr addrspace(1) }>
%struct.Inner = type { float, ptr addrspace(1) }
%struct.Nested = type { ptr addrspace(1) }

declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare ptr addrspace(2) @air.get_read_sampler()
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)
declare i1 @air.is_null_texture_2d(ptr addrspace(1))
declare float @air.convert.f.f32.u.i32(i32)

define void @argument_buffers(ptr addrspace(2) noundef align 8 %args, ptr addrspace(1) noundef %out, i32 noundef %t) {
entry:
  %t64 = zext i32 %t to i64
  %base = mul i64 %t64, 4

  ; word 0: constants and pointers
  %pdata = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 2
  %data = load ptr addrspace(1), ptr addrspace(2) %pdata, align 8
  %pd = getelementptr inbounds float, ptr addrspace(1) %data, i64 %t64
  %d = load float, ptr addrspace(1) %pd, align 4
  %pscale = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 0
  %scale = load float, ptr addrspace(2) %pscale, align 8
  %ds = fmul float %d, %scale
  %pk = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 5, i32 0
  %k = load float, ptr addrspace(2) %pk, align 8
  %dk = fadd float %ds, %k
  %pp = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 5, i32 1
  %p = load ptr addrspace(1), ptr addrspace(2) %pp, align 8
  %p0 = load float, ptr addrspace(1) %p, align 4
  %w0 = fadd float %dk, %p0
  %o0 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %base
  store float %w0, ptr addrspace(1) %o0, align 4

  ; word 1: a texture sampled with a sampler, both members
  %psmp = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 4
  %smp = load ptr addrspace(2), ptr addrspace(2) %psmp, align 8
  %ptex = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 3
  %tex = load ptr addrspace(1), ptr addrspace(2) %ptex, align 8
  %s = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %tex, ptr addrspace(2) %smp, <2 x float> <float 5.000000e-01, float 5.000000e-01>, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %sv = extractvalue { <4 x float>, i8 } %s, 0
  %sx = extractelement <4 x float> %sv, i64 0
  %b1 = add i64 %base, 1
  %o1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %b1
  store float %sx, ptr addrspace(1) %o1, align 4

  ; word 2: an element of an array of textures, chosen per thread
  %i = urem i32 %t, 3
  %i64 = zext i32 %i to i64
  %ptexi = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 6, i64 %i64
  %texi = load ptr addrspace(1), ptr addrspace(2) %ptexi, align 8
  %rs = call ptr addrspace(2) @air.get_read_sampler()
  %r = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %texi, ptr addrspace(2) %rs, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, i32 0, i32 0)
  %rv = extractvalue { <4 x float>, i8 } %r, 0
  %ry = extractelement <4 x float> %rv, i64 1
  %b2 = add i64 %base, 2
  %o2 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %b2
  store float %ry, ptr addrspace(1) %o2, align 4

  ; word 3: a constant, and whether two members are nil
  %pcount = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 7
  %count = load i32, ptr addrspace(2) %pcount, align 8
  %countf = call float @air.convert.f.f32.u.i32(i32 %count)
  %pnone = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 10
  %none = load ptr addrspace(1), ptr addrspace(2) %pnone, align 8
  %nonenull = call i1 @air.is_null_texture_2d(ptr addrspace(1) %none)
  %a = select i1 %nonenull, float 1.000000e+03, float 0.000000e+00
  %texnull = call i1 @air.is_null_texture_2d(ptr addrspace(1) %tex)
  %b = select i1 %texnull, float 1.000000e+06, float 0.000000e+00
  %ca = fadd float %countf, %a
  %w3 = fadd float %ca, %b
  %b3 = add i64 %base, 3
  %o3 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %b3
  store float %w3, ptr addrspace(1) %o3, align 4

  ; a texture of an argument buffer that a member points to, written
  %pnested = getelementptr inbounds %struct.Args, ptr addrspace(2) %args, i64 0, i32 9
  %nested = load ptr addrspace(2), ptr addrspace(2) %pnested, align 8
  %pw = getelementptr inbounds %struct.Nested, ptr addrspace(2) %nested, i64 0, i32 0
  %w = load ptr addrspace(1), ptr addrspace(2) %pw, align 8
  %tf = call float @air.convert.f.f32.u.i32(i32 %t)
  %t2 = fmul float %tf, 2.000000e+00
  %c0 = insertelement <4 x float> <float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>, float %tf, i32 0
  %c = insertelement <4 x float> %c0, float %t2, i32 1
  %coord0 = insertelement <2 x i32> zeroinitializer, i32 %t, i32 0
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %w, <2 x i32> %coord0, <4 x float> %c, i32 0, i32 2)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @argument_buffers, !3, !4}
!3 = !{}
!4 = !{!5, !30, !31}
!5 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 96, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !6, !"air.arg_type_size", i32 96, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Args", !"air.arg_name", !"args"}
!6 = !{i32 0, i32 4, i32 0, !"float", !"scale", !"air.indirect_argument", !7, i32 8, i32 8, i32 0, !"float", !"data", !"air.indirect_argument", !8, i32 16, i32 8, i32 0, !"texture2d<float, sample>", !"tex", !"air.indirect_argument", !9, i32 24, i32 8, i32 0, !"sampler", !"smp", !"air.indirect_argument", !10, !"air.struct_type_info", !11, i32 32, i32 16, i32 0, !"Inner", !"inner", !"air.indirect_argument", i32 4, i32 48, i32 24, i32 0, !"array<texture2d<float, sample>, 3>", !"texs", !"air.indirect_argument", !14, i32 72, i32 4, i32 0, !"uint", !"count", !"air.indirect_argument", !15, i32 80, i32 8, i32 0, !"Nested", !"nested", !"air.indirect_argument", !16, i32 88, i32 8, i32 0, !"texture2d<float, sample>", !"none", !"air.indirect_argument", !19}
!7 = !{i32 0, !"air.indirect_constant", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"scale"}
!8 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"data"}
!9 = !{i32 2, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"tex"}
!10 = !{i32 3, !"air.sampler", !"air.location_index", i32 3, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"smp"}
!11 = !{i32 0, i32 4, i32 0, !"float", !"k", !"air.indirect_argument", !12, i32 8, i32 8, i32 0, !"float", !"p", !"air.indirect_argument", !13}
!12 = !{i32 0, !"air.indirect_constant", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"k"}
!13 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"p"}
!14 = !{i32 5, !"air.texture", !"air.location_index", i32 6, i32 3, !"air.sample", !"air.arg_type_name", !"array<texture2d<float, sample>, 3>", !"air.arg_name", !"texs"}
!15 = !{i32 6, !"air.indirect_constant", !"air.location_index", i32 9, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"count"}
!16 = !{i32 7, !"air.indirect_buffer", !"air.location_index", i32 10, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !17, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Nested", !"air.arg_name", !"nested"}
!17 = !{i32 0, i32 8, i32 0, !"texture2d<float, write>", !"w", !"air.indirect_argument", !18}
!18 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"w"}
!19 = !{i32 8, !"air.texture", !"air.location_index", i32 11, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"none"}
!30 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!31 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"t"}
