; Copyright (C) 2026 Lubos Dolezel
; ModuleID = 'src/s_arrayshort.metal'
source_filename = "src/s_arrayshort.metal"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

%struct._texture_2d_array_t = type opaque
%"struct.metal::_imageblock_base" = type { %struct._imageblock_t addrspace(4)* }
%struct._imageblock_t = type opaque

; Function Attrs: mustprogress nounwind willreturn
define void @f(%struct._texture_2d_array_t addrspace(1)* %0, %"struct.metal::_imageblock_base" %1, <2 x i16> noundef %2) local_unnamed_addr #0 {
  %4 = icmp eq <2 x i16> %2, zeroinitializer
  %5 = tail call i1 @air.all.v2i1(<2 x i1> %4) #4
  br i1 %5, label %6, label %8

6:                                                ; preds = %3
  %7 = tail call i8 addrspace(4)* @air.imageblock_data(<2 x i16> %2, i32 0, i16 0) #5
  tail call void @air.write_imageblock_slice_to_texture_2d_array.i16.v4f32(%struct._texture_2d_array_t addrspace(1)* nocapture %0, i8 addrspace(4)* nocapture %7, i1 false, <2 x i16> zeroinitializer, <2 x i16> undef, <2 x i16> zeroinitializer, i16 2, i16 0, i1 false, i32 2) #6
  br label %8

8:                                                ; preds = %6, %3
  ret void
}

; Function Attrs: mustprogress nofree nosync nounwind readnone willreturn
declare i1 @air.all.v2i1(<2 x i1>) local_unnamed_addr #1

; Function Attrs: mustprogress nofree nounwind readonly willreturn
declare i8 addrspace(4)* @air.imageblock_data(<2 x i16>, i32, i16) local_unnamed_addr #2

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.write_imageblock_slice_to_texture_2d_array.i16.v4f32(%struct._texture_2d_array_t addrspace(1)* nocapture, i8 addrspace(4)* nocapture, i1, <2 x i16>, <2 x i16>, <2 x i16>, i16, i16, i1, i32) local_unnamed_addr #3

attributes #0 = { mustprogress nounwind willreturn "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="32" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { mustprogress nofree nosync nounwind readnone willreturn }
attributes #2 = { mustprogress nofree nounwind readonly willreturn }
attributes #3 = { argmemonly mustprogress nounwind willreturn }
attributes #4 = { nounwind readnone willreturn }
attributes #5 = { nounwind readonly willreturn }
attributes #6 = { argmemonly nounwind willreturn }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7, !8}
!air.kernel = !{!9}
!air.compile_options = !{!16, !17, !18}
!llvm.ident = !{!19}
!air.version = !{!20}
!air.language_version = !{!21}
!air.source_file_name = !{!22}

!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 26, i32 5]}
!1 = !{i32 1, !"wchar_size", i32 4}
!2 = !{i32 7, !"frame-pointer", i32 2}
!3 = !{i32 7, !"air.max_device_buffers", i32 31}
!4 = !{i32 7, !"air.max_constant_buffers", i32 31}
!5 = !{i32 7, !"air.max_threadgroup_buffers", i32 31}
!6 = !{i32 7, !"air.max_textures", i32 128}
!7 = !{i32 7, !"air.max_read_write_textures", i32 8}
!8 = !{i32 7, !"air.max_samplers", i32 16}
!9 = !{void (%struct._texture_2d_array_t addrspace(1)*, %"struct.metal::_imageblock_base", <2 x i16>)* @f, !10, !11}
!10 = !{}
!11 = !{!12, !13, !15}
!12 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d_array<float, write>", !"air.arg_name", !"t"}
!13 = !{i32 1, !"air.imageblock", !"explicit", !"air.imageblock_data_size", i32 32, !"air.struct_type_info", !14, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"imageblock<C, layout_explicit>", !"air.arg_name", !"b"}
!14 = !{i32 0, i32 16, i32 0, !"float4", !"m", i32 16, i32 4, i32 0, !"float", !"other"}
!15 = !{i32 2, !"air.thread_position_in_threadgroup", !"air.arg_type_name", !"ushort2", !"air.arg_name", !"l"}
!16 = !{!"air.compile.denorms_disable"}
!17 = !{!"air.compile.fast_math_enable"}
!18 = !{!"air.compile.framebuffer_fetch_enable"}
!19 = !{!"Apple metal version 32023.883 (metalfe-32023.883)"}
!20 = !{i32 2, i32 8, i32 0}
!21 = !{!"Metal", i32 3, i32 2, i32 0}
!22 = !{!"/private/tmp/vdmc.8Z9L/src/s_arrayshort.metal"}
