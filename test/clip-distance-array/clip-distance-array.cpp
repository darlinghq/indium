// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// A vertex function with an array of clip distances whose metadata does not say how many there are: the type of the
// member does. One distance keeps the right half of the target and the other the lower half, so a quarter is drawn.

#include "../air-fragment-test.hpp"
#include "../air-authored-test.hpp"

namespace {

const char* vertexSource = R"(
define { <4 x float>, [2 x float] } @clipped(i32 %vid) {
  %second = icmp eq i32 %vid, 1
  %third = icmp eq i32 %vid, 2
  %x = select i1 %second, float 3.0, float -1.0
  %y = select i1 %third, float -3.0, float 1.0
  %p0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  %down = fneg float %y
  %r0 = insertvalue { <4 x float>, [2 x float] } undef, <4 x float> %p1, 0
  %r1 = insertvalue { <4 x float>, [2 x float] } %r0, float %x, 1, 0
  %r2 = insertvalue { <4 x float>, [2 x float] } %r1, float %down, 1, 1
  ret { <4 x float>, [2 x float] } %r2
}
!air.vertex = !{!0}
!0 = !{ptr @clipped, !1, !2}
!1 = !{!3, !4}
!2 = !{!5}
!3 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!4 = !{!"air.clip_distance", !"air.arg_type_name", !"float", !"air.arg_name", !"distances"}
!5 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
)";

const char* fragmentSource = R"(
define <4 x float> @one() {
  ret <4 x float> <float 1.0, float 1.0, float 1.0, float 1.0>
}
!air.fragment = !{!0}
!0 = !{ptr @one, !1, !2}
!1 = !{!3}
!2 = !{}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
)";

}

// only the quarter kept by both clip distances is drawn; Example (#bybylang): for x, y in target { check (pixel(x, y) == 1) == (x >= side/2 and y >= side/2) }
int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		constexpr size_t side = 8;
		auto vertex = AirTest::authoredLibrary(gpu.device, vertexSource, Iridium::AIR::Function::Type::Vertex, { "clipped" })->newFunction("clipped");
		auto fragment = AirTest::authoredLibrary(gpu.device, fragmentSource, Iridium::AIR::Function::Type::Fragment, { "one" })->newFunction("one");
		auto pixels = AirTest::draw(gpu, vertex, fragment, side, side, 1, Indium::PrimitiveType::Triangle, 3, [](auto&) {});
		for (size_t y = 0; y < side; ++y) {
			for (size_t x = 0; x < side; ++x) {
				bool kept = x >= side / 2 && y >= side / 2;
				if ((pixels[y * side + x][0] == 1) != kept) {
					throw std::runtime_error("pixel " + std::to_string(x) + ", " + std::to_string(y) + (kept ? " was clipped" : " was not clipped"));
				}
			}
		}
		std::puts("PASS two clip distances without a count");
	});
}
