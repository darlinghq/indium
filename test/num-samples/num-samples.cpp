// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// get_num_samples() in a fragment function gives the sample count of the render pipeline: one function, drawn with 1 and
// with 4 samples.

#include "../air-fragment-test.hpp"
#include "../air-authored-test.hpp"

namespace {

// a triangle that covers the target
const char* vertexSource = R"(
define <4 x float> @cover(i32 %vid) {
  %second = icmp eq i32 %vid, 1
  %third = icmp eq i32 %vid, 2
  %x = select i1 %second, float 3.0, float -1.0
  %y = select i1 %third, float 3.0, float -1.0
  %p0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  ret <4 x float> %p1
}
!air.vertex = !{!0}
!0 = !{ptr @cover, !1, !2}
!1 = !{!3}
!2 = !{!4}
!3 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!4 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
)";

const char* fragmentSource = R"(
declare i32 @air.get_num_samples.i32()
define <4 x float> @count() {
  %n = call i32 @air.get_num_samples.i32()
  %f = uitofp i32 %n to float
  %c = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %f, i32 0
  ret <4 x float> %c
}
!air.fragment = !{!0}
!0 = !{ptr @count, !1, !2}
!1 = !{!3}
!2 = !{}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
)";

}

// draws with 1 and 4 samples and reads the count back from the pixels; Example (#bybylang): for samples in [1, 4] { for pixel in draw(samples) { check pixel.r == samples } }
int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		auto vertex = AirTest::authoredLibrary(gpu.device, vertexSource, Iridium::AIR::Function::Type::Vertex, { "cover" })->newFunction("cover");
		auto fragment = AirTest::authoredLibrary(gpu.device, fragmentSource, Iridium::AIR::Function::Type::Fragment, { "count" })->newFunction("count");
		for (size_t samples: { 1, 4 }) {
			for (const auto& pixel: AirTest::draw(gpu, vertex, fragment, 4, 4, samples, Indium::PrimitiveType::Triangle, 3, [](auto&) {})) {
				if (pixel[0] != static_cast<float>(samples) || pixel[3] != 1) {
					std::fprintf(stderr, "with %zu samples: got %g\n", samples, pixel[0]);
					throw std::runtime_error("get_num_samples() is not the sample count of the pipeline");
				}
			}
			std::printf("PASS get_num_samples() with %zu samples\n", samples);
		}
	});
}
