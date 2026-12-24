; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for:
;
;   kernel void convert16(texture2d<ushort, access::read> u [[texture(0)]],
;                         texture2d<short> s [[texture(1)]],
;                         texture2d<ushort, access::read_write> rw [[texture(2)]],
;                         texture2d<ushort, access::write> uo [[texture(3)]],
;                         texture2d<short, access::write> so [[texture(4)]],
;                         sampler smp [[sampler(0)]], uint2 pos [[thread_position_in_grid]]) {
;       uo.write(u.read(pos) + 1, pos);
;       so.write(s.sample(smp, (float2(pos) + 0.5) / 4.0) - 1, pos);
;       rw.write(rw.read(pos) ^ 0x8000, pos);
;   }
;
; Assemble and wrap it as README.md describes.

source_filename = "short-textures"
target triple = "air64-apple-macosx14.0.0"

declare <4 x i16> @air.read_texture_2d.v4u16(ptr addrspace(1), <2 x i32>, i32)
declare { <4 x i16>, i8 } @air.sample_texture_2d.v4i16(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare void @air.write_texture_2d.v4u16(ptr addrspace(1), <2 x i32>, <4 x i16>, i32)
declare void @air.write_texture_2d.v4i16(ptr addrspace(1), <2 x i32>, <4 x i16>, i32)

define void @convert16(ptr addrspace(1) %u, ptr addrspace(1) %s, ptr addrspace(1) %rw, ptr addrspace(1) %uo, ptr addrspace(1) %so, ptr addrspace(2) %smp, <2 x i32> %pos) {
entry:
  %ut = call <4 x i16> @air.read_texture_2d.v4u16(ptr addrspace(1) %u, <2 x i32> %pos, i32 0)
  %ut1 = add <4 x i16> %ut, <i16 1, i16 1, i16 1, i16 1>
  call void @air.write_texture_2d.v4u16(ptr addrspace(1) %uo, <2 x i32> %pos, <4 x i16> %ut1, i32 0)

  %posf = uitofp <2 x i32> %pos to <2 x float>
  %center = fadd <2 x float> %posf, <float 5.000000e-01, float 5.000000e-01>
  %coords = fmul <2 x float> %center, <float 2.500000e-01, float 2.500000e-01>
  %sample = call { <4 x i16>, i8 } @air.sample_texture_2d.v4i16(ptr addrspace(1) %s, ptr addrspace(2) %smp, <2 x float> %coords, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %st = extractvalue { <4 x i16>, i8 } %sample, 0
  %st1 = sub <4 x i16> %st, <i16 1, i16 1, i16 1, i16 1>
  call void @air.write_texture_2d.v4i16(ptr addrspace(1) %so, <2 x i32> %pos, <4 x i16> %st1, i32 0)

  %rt = call <4 x i16> @air.read_texture_2d.v4u16(ptr addrspace(1) %rw, <2 x i32> %pos, i32 0)
  %rt1 = xor <4 x i16> %rt, <i16 -32768, i16 -32768, i16 -32768, i16 -32768>
  call void @air.write_texture_2d.v4u16(ptr addrspace(1) %rw, <2 x i32> %pos, <4 x i16> %rt1, i32 0)
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @convert16, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10, !11}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<ushort, read>", !"air.arg_name", !"u"}
!6 = !{i32 1, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<short, sample>", !"air.arg_name", !"s"}
!7 = !{i32 2, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<ushort, read_write>", !"air.arg_name", !"rw"}
!8 = !{i32 3, !"air.texture", !"air.location_index", i32 3, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<ushort, write>", !"air.arg_name", !"uo"}
!9 = !{i32 4, !"air.texture", !"air.location_index", i32 4, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<short, write>", !"air.arg_name", !"so"}
!10 = !{i32 5, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"smp"}
!11 = !{i32 6, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"pos"}
