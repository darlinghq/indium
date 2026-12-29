// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <array>
#include <optional>
#include <string_view>
#include <iridium/spirv.hpp>

namespace Iridium {

enum class PixelEncoding { Unorm, Snorm, Srgb, Rg11b10f, Rgb9e5 };

struct PixelFormat {
	std::string_view name;
	std::string_view air;
	PixelEncoding encoding;
	unsigned channels;
	unsigned wordBits;
	std::array<unsigned, 4> bits;
};

namespace PixelPackingDetail {

using namespace SPIRV;

// Metal Shading Language Table 2.6 gives the storage and Chapter 8 gives the conversions.
inline constexpr PixelFormat formats[] = {
	{ "r8unorm", "unorm1x8", PixelEncoding::Unorm, 1, 8, { 8 } },
	{ "r8snorm", "snorm1x8", PixelEncoding::Snorm, 1, 8, { 8 } },
	{ "r16unorm", "unorm1x16", PixelEncoding::Unorm, 1, 16, { 16 } },
	{ "r16snorm", "snorm1x16", PixelEncoding::Snorm, 1, 16, { 16 } },
	{ "rg8unorm", "unorm2x8", PixelEncoding::Unorm, 2, 16, { 8, 8 } },
	{ "rg8snorm", "snorm2x8", PixelEncoding::Snorm, 2, 16, { 8, 8 } },
	{ "rg16unorm", "unorm2x16", PixelEncoding::Unorm, 2, 32, { 16, 16 } },
	{ "rg16snorm", "snorm2x16", PixelEncoding::Snorm, 2, 32, { 16, 16 } },
	{ "rgba8unorm", "unorm4x8", PixelEncoding::Unorm, 4, 32, { 8, 8, 8, 8 } },
	{ "rgba8snorm", "snorm4x8", PixelEncoding::Snorm, 4, 32, { 8, 8, 8, 8 } },
	{ "rgba16unorm", "unorm4x16", PixelEncoding::Unorm, 4, 64, { 16, 16, 16, 16 } },
	{ "rgba16snorm", "snorm4x16", PixelEncoding::Snorm, 4, 64, { 16, 16, 16, 16 } },
	{ "srgba8unorm", "unorm4x8.srgb", PixelEncoding::Srgb, 4, 32, { 8, 8, 8, 8 } },
	{ "rgb10a2", "unorm.rgb10a2", PixelEncoding::Unorm, 4, 32, { 10, 10, 10, 2 } },
	{ "rg11b10f", "unorm.rg11b10f", PixelEncoding::Rg11b10f, 3, 32, { 11, 11, 10 } },
	{ "rgb9e5", "unorm.rgb9e5", PixelEncoding::Rgb9e5, 3, 32, { 9, 9, 9 } },
};

class PixelConversion {
public:
	PixelConversion(Builder& builder, const PixelFormat& format, bool pixelSrgb):
		builder(builder), format(format), pixelSrgb(pixelSrgb) {}

	ResultID pack(ResultID value, ResultID inputType, ResultID outputType);
	ResultID unpack(ResultID value, ResultID inputType, ResultID outputType);

private:
	Builder& builder;
	const PixelFormat& format;
	const bool pixelSrgb;
	const ResultID f32 = builder.declareType(Type(Type::FloatTag {}, 32));
	const ResultID u32 = builder.declareType(Type(Type::IntegerTag {}, 32, false));
	const ResultID i32 = builder.declareType(Type(Type::IntegerTag {}, 32, true));
	const ResultID wordType = builder.declareType(Type(Type::IntegerTag {}, format.wordBits, false));
	const ResultID floats = laneType(f32);
	const ResultID uints = laneType(u32);
	const ResultID ints = laneType(i32);
	const ResultID bools = laneType(builder.declareType(Type(Type::BooleanTag {})));
	const bool snorm = format.encoding == PixelEncoding::Snorm;

	ResultID laneType(ResultID scalar) {
		return format.channels == 1 ? scalar : builder.declareType(Type(Type::VectorTag {}, format.channels, scalar));
	}

	template<typename Element, typename Value>
	ResultID constant(ResultID type, Value value) {
		std::vector<ResultID> lanes;
		for (unsigned i = 0; i < format.channels; ++i) {
			lanes.push_back(builder.declareConstantScalar<Element>(value(i)));
		}
		return format.channels == 1 ? lanes.front() : builder.declareConstantComposite(type, lanes);
	}

	ResultID f(float value) {
		return constant<float>(floats, [=](unsigned) { return value; });
	}

	ResultID u(uint32_t value) {
		return constant<uint32_t>(uints, [=](unsigned) { return value; });
	}

	ResultID binary(Opcode op, ResultID type, ResultID a, ResultID b) {
		return builder.encodeArithBinop(op, type, a, b);
	}

	ResultID glsl(GLSLOpcode op, ResultID type, const std::vector<ResultID>& args) {
		return builder.encodeGLSLOp(op, type, args);
	}

	ResultID select(ResultID type, ResultID condition, ResultID a, ResultID b) {
		return builder.encodeOp(Opcode::Select, type, { condition, a, b });
	}

	ResultID clamp(ResultID value, float low, float high) {
		return glsl(GLSLOpcode::NClamp, floats, { value, f(low), f(high) });
	}

	ResultID splat(ResultID type, ResultID value) {
		return format.channels == 1 ? value : builder.encodeOp(Opcode::CompositeConstruct, type,
			std::vector<ResultID>(format.channels, value));
	}

	ResultID mask() {
		return constant<uint32_t>(uints, [&](unsigned i) { return (1u << format.bits[i]) - 1; });
	}

	ResultID normalizedScale(bool reciprocal) {
		return constant<float>(floats, [&](unsigned i) {
			const auto maximum = static_cast<float>((1u << (format.bits[i] - snorm)) - 1);
			return reciprocal ? 1.0f / maximum : maximum;
		});
	}

	unsigned offset(unsigned i) {
		unsigned result = 0;
		for (unsigned lane = 0; lane < i; ++lane) result += format.bits[lane];
		return result;
	}

	std::optional<GLSLOpcode> nativeConversion(bool pack);
	ResultID placeFields(ResultID fields);
	ResultID shiftFields(ResultID word);
	ResultID packNormalized(ResultID value);
	ResultID unpackNormalized(ResultID fields);
	ResultID srgbTransfer(ResultID value, bool encode);
	ResultID packUnsignedFloat(ResultID value);
	ResultID unpackUnsignedFloat(ResultID fields);
	ResultID packSharedExponent(ResultID value);
	ResultID unpackSharedExponent(ResultID fields, ResultID word);
};

inline std::optional<GLSLOpcode> PixelConversion::nativeConversion(bool pack) {
	if (format.channels == 4 && format.bits[0] == 8 && (!pack || format.encoding != PixelEncoding::Srgb)) {
		return snorm ? (pack ? GLSLOpcode::PackSnorm4x8 : GLSLOpcode::UnpackSnorm4x8)
			: (pack ? GLSLOpcode::PackUnorm4x8 : GLSLOpcode::UnpackUnorm4x8);
	}
	if (format.channels == 2 && format.bits[0] == 16) {
		return snorm ? (pack ? GLSLOpcode::PackSnorm2x16 : GLSLOpcode::UnpackSnorm2x16)
			: (pack ? GLSLOpcode::PackUnorm2x16 : GLSLOpcode::UnpackUnorm2x16);
	}
	return std::nullopt;
}

inline ResultID PixelConversion::placeFields(ResultID fields) {
	const bool wide = format.wordBits == 64;
	const auto element = wide ? wordType : u32;
	const auto words = laneType(element);
	if (wide) fields = builder.encodeUConvert(words, fields);
	if (format.channels == 1) return fields;

	const auto shifts = wide ? constant<uint64_t>(words, [&](unsigned i) { return offset(i); })
		: constant<uint32_t>(words, [&](unsigned i) { return offset(i); });
	const auto placed = binary(Opcode::ShiftLeftLogical, words, fields, shifts);
	auto word = builder.encodeCompositeExtract(element, placed, { 0 });
	for (unsigned i = 1; i < format.channels; ++i) {
		word = binary(Opcode::BitwiseOr, element, word, builder.encodeCompositeExtract(element, placed, { i }));
	}
	return word;
}

inline ResultID PixelConversion::shiftFields(ResultID word) {
	const bool wide = format.wordBits == 64;
	const auto words = wide ? laneType(wordType) : uints;
	auto fields = splat(words, word);
	if (format.channels > 1) {
		const auto shifts = wide ? constant<uint64_t>(words, [&](unsigned i) { return offset(i); })
			: constant<uint32_t>(words, [&](unsigned i) { return offset(i); });
		fields = binary(Opcode::ShiftRightLogical, words, fields, shifts);
	}
	if (wide) fields = builder.encodeUConvert(uints, fields);
	return fields;
}

inline ResultID PixelConversion::srgbTransfer(ResultID value, bool encode) {
	const auto threshold = f(encode ? 0.0031308f : 0.04045f);
	const auto lowSegment = binary(Opcode::FOrdLessThanEqual, bools, value, threshold);
	const auto low = binary(Opcode::FMul, floats, value, f(encode ? 12.92f : 1.0f / 12.92f));
	const auto base = encode ? glsl(GLSLOpcode::FMax, floats, { value, threshold })
		: binary(Opcode::FMul, floats, binary(Opcode::FAdd, floats, value, f(0.055f)), f(1.0f / 1.055f));
	auto high = glsl(GLSLOpcode::Pow, floats, { base, f(encode ? 1.0f / 2.4f : 2.4f) });
	if (encode) {
		high = binary(Opcode::FSub, floats, binary(Opcode::FMul, floats, high, f(1.055f)), f(0.055f));
	}
	auto color = select(floats, lowSegment, low, high);
	if (!encode && pixelSrgb) {
		// QUIRK: pixel loads return the nearest multiple of 1/4095 for sRGB color.
		// Evidence: the measured conversion in mslc's Pixel data types notes. Test: explicit-imageblock-ibtypes.
		const auto units = binary(Opcode::FMul, floats, color, f(4095));
		color = binary(Opcode::FMul, floats, glsl(GLSLOpcode::RoundEven, floats, { units }), f(1.0f / 4095.0f));
	}
	return builder.encodeVectorShuffle(floats, color, value, { 0, 1, 2, 7 });
}

inline ResultID PixelConversion::packNormalized(ResultID value) {
	if (snorm) {
		value = select(floats, builder.encodeOp(Opcode::IsNan, bools, { value }), f(0), value);
	}
	value = clamp(value, snorm ? -1.0f : 0.0f, 1.0f);
	const bool srgb = format.encoding == PixelEncoding::Srgb;
	if (srgb) value = srgbTransfer(value, true);
	const auto scaled = binary(Opcode::FMul, floats, value, normalizedScale(false));
	auto rounded = glsl(GLSLOpcode::RoundEven, floats, { scaled });
	if (srgb) {
		// MSL adds 0.5 before dropping the fractional part of the color fields.
		builder.addDecoration(scaled, Decoration { DecorationType::NoContraction, {} });
		const auto biased = binary(Opcode::FAdd, floats, scaled, f(0.5f));
		rounded = builder.encodeVectorShuffle(floats, biased, rounded, { 0, 1, 2, 7 });
	}
	if (!snorm) return builder.encodeOp(Opcode::ConvertFToU, uints, { rounded });
	const auto signedFields = builder.encodeOp(Opcode::ConvertFToS, ints, { rounded });
	return binary(Opcode::BitwiseAnd, uints, builder.encodeBitcast(uints, signedFields), mask());
}

inline ResultID PixelConversion::unpackNormalized(ResultID fields) {
	if (snorm) {
		const auto signedFields = builder.encodeOp(Opcode::BitFieldSExtract, ints,
			{ builder.encodeBitcast(ints, fields), builder.declareConstantScalar<uint32_t>(0), builder.declareConstantScalar<uint32_t>(format.bits[0]) });
		const auto converted = builder.encodeOp(Opcode::ConvertSToF, floats, { signedFields });
		const auto normalized = binary(Opcode::FMul, floats, converted, normalizedScale(true));
		return glsl(GLSLOpcode::FMax, floats, { normalized, f(-1) });
	}
	const auto converted = builder.encodeConvertUToF(floats, binary(Opcode::BitwiseAnd, uints, fields, mask()));
	return binary(Opcode::FMul, floats, converted, normalizedScale(true));
}

inline ResultID PixelConversion::packUnsignedFloat(ResultID value) {
	const auto shift = constant<uint32_t>(uints, [&](unsigned i) { return 28 - format.bits[i]; });
	const auto infinity = constant<uint32_t>(uints, [&](unsigned i) { return 31u << (format.bits[i] - 5); });
	const auto midpointBias = constant<uint32_t>(uints, [&](unsigned i) { return (1u << (27 - format.bits[i])) - 1; });
	const auto bits = builder.encodeBitcast(uints, value);

	// Drop the extra significand bits, adding one on ties only if the retained field is odd.
	const auto rebased = binary(Opcode::ISub, uints, bits, u(112u << 23));
	const auto retained = binary(Opcode::ShiftRightLogical, uints, rebased, shift);
	const auto odd = binary(Opcode::BitwiseAnd, uints, retained, u(1));
	const auto bias = binary(Opcode::IAdd, uints, midpointBias, odd);
	auto normal = binary(Opcode::ShiftRightLogical, uints, binary(Opcode::IAdd, uints, rebased, bias), shift);
	normal = glsl(GLSLOpcode::UMin, uints, { normal, binary(Opcode::ISub, uints, infinity, u(1)) });
	normal = select(uints, binary(Opcode::IEqual, bools, bits, u(0x7f800000)), infinity, normal);

	// Subnormal fields count units of 2^(-14 - mantissaBits).
	const auto subnormalScale = constant<float>(floats, [&](unsigned i) { return static_cast<float>(1u << (9 + format.bits[i])); });
	const auto units = binary(Opcode::FMul, floats, clamp(value, 0, 0x1p-14f), subnormalScale);
	const auto subnormal = builder.encodeOp(Opcode::ConvertFToU, uints, { glsl(GLSLOpcode::RoundEven, floats, { units }) });
	auto field = select(uints, binary(Opcode::ULessThan, bools, bits, u(113u << 23)), subnormal, normal);
	field = select(uints, binary(Opcode::UGreaterThanEqual, bools, bits, u(0x80000000)), u(0), field);
	const auto nan = constant<uint32_t>(uints, [&](unsigned i) { return 63u << (format.bits[i] - 6); });
	return select(uints, builder.encodeOp(Opcode::IsNan, bools, { value }), nan, field);
}

inline ResultID PixelConversion::unpackUnsignedFloat(ResultID fields) {
	fields = binary(Opcode::BitwiseAnd, uints, fields, mask());
	const auto mantissa = constant<uint32_t>(uints, [&](unsigned i) { return format.bits[i] - 5; });
	const auto shift = constant<uint32_t>(uints, [&](unsigned i) { return 28 - format.bits[i]; });
	const auto exponent = binary(Opcode::ShiftRightLogical, uints, fields, mantissa);
	const auto moved = binary(Opcode::ShiftLeftLogical, uints, fields, shift);
	const auto bias = select(uints, binary(Opcode::IEqual, bools, exponent, u(31)), u(224u << 23), u(112u << 23));
	const auto normal = builder.encodeBitcast(floats, binary(Opcode::IAdd, uints, moved, bias));
	const auto subnormalScale = constant<float>(floats, [&](unsigned i) { return 1.0f / (1u << (9 + format.bits[i])); });
	const auto subnormal = binary(Opcode::FMul, floats, builder.encodeConvertUToF(floats, fields), subnormalScale);
	return select(floats, binary(Opcode::IEqual, bools, exponent, u(0)), subnormal, normal);
}

inline ResultID PixelConversion::packSharedExponent(ResultID value) {
	const auto word = [&](uint32_t x) { return builder.declareConstantScalar<uint32_t>(x); };
	value = clamp(value, 0, 65408);
	auto largest = glsl(GLSLOpcode::FMax, f32, { builder.encodeCompositeExtract(f32, value, { 0 }),
		builder.encodeCompositeExtract(f32, value, { 1 }) });
	largest = glsl(GLSLOpcode::FMax, f32, { largest, builder.encodeCompositeExtract(f32, value, { 2 }) });

	// The initial float exponent is at least -16. Carry if the largest mantissa would round to 512.
	const auto bits = builder.encodeBitcast(u32, largest);
	const auto exponentBits = binary(Opcode::BitwiseAnd, u32, bits, word(0x7f800000));
	const auto base = glsl(GLSLOpcode::UMax, u32, { exponentBits, word(111u << 23) });
	const auto carryAt = binary(Opcode::BitwiseOr, u32, base, word(0x7fc000));
	const auto carry = binary(Opcode::UGreaterThanEqual, builder.declareType(Type(Type::BooleanTag {})), bits, carryAt);
	const auto biased = binary(Opcode::IAdd, u32, base, select(u32, carry, word(1u << 23), word(0)));

	const auto inverse = builder.encodeBitcast(f32, binary(Opcode::ISub, u32, word(262u << 23), biased));
	const auto units = binary(Opcode::FMul, floats, value, splat(floats, inverse));
	const auto whole = glsl(GLSLOpcode::Floor, floats, { units });
	const auto fraction = binary(Opcode::FSub, floats, units, whole);
	const auto up = binary(Opcode::FOrdGreaterThanEqual, bools, fraction, f(0.5f));
	const auto rounded = binary(Opcode::FAdd, floats, whole, select(floats, up, f(1), f(0)));
	const auto fields = placeFields(builder.encodeOp(Opcode::ConvertFToU, uints, { rounded }));
	const auto exponent = binary(Opcode::ISub, u32, binary(Opcode::ShiftRightLogical, u32, biased, word(23)), word(111));
	return binary(Opcode::BitwiseOr, u32, fields, binary(Opcode::ShiftLeftLogical, u32, exponent, word(27)));
}

inline ResultID PixelConversion::unpackSharedExponent(ResultID fields, ResultID word) {
	const auto exponent = binary(Opcode::ShiftRightLogical, u32, word, builder.declareConstantScalar<uint32_t>(27));
	const auto biased = binary(Opcode::IAdd, u32, exponent, builder.declareConstantScalar<uint32_t>(103));
	const auto scale = builder.encodeBitcast(f32, binary(Opcode::ShiftLeftLogical, u32, biased, builder.declareConstantScalar<uint32_t>(23)));
	fields = binary(Opcode::BitwiseAnd, uints, fields, mask());
	return binary(Opcode::FMul, floats, builder.encodeConvertUToF(floats, fields), splat(floats, scale));
}

inline ResultID PixelConversion::pack(ResultID value, ResultID inputType, ResultID outputType) {
	if (inputType != floats) value = builder.encodeFConvert(floats, value);
	ResultID packed;
	if (auto opcode = nativeConversion(true)) {
		return glsl(*opcode, outputType, { value });
	}
	if (format.encoding == PixelEncoding::Rgb9e5) {
		packed = packSharedExponent(value);
	} else {
		packed = placeFields(format.encoding == PixelEncoding::Rg11b10f ? packUnsignedFloat(value) : packNormalized(value));
	}
	if (format.wordBits < 32) packed = builder.encodeUConvert(wordType, packed);
	return outputType == wordType ? packed : builder.encodeBitcast(outputType, packed);
}

inline ResultID PixelConversion::unpack(ResultID word, ResultID inputType, ResultID outputType) {
	ResultID value;
	if (auto opcode = nativeConversion(false)) {
		value = glsl(*opcode, floats, { word });
		if (format.encoding == PixelEncoding::Srgb) value = srgbTransfer(value, false);
	} else {
		if (inputType != wordType) word = builder.encodeBitcast(wordType, word);
		if (format.wordBits < 32) word = builder.encodeUConvert(u32, word);
		auto fields = shiftFields(word);
		if (format.encoding == PixelEncoding::Rg11b10f) {
			value = unpackUnsignedFloat(fields);
		} else if (format.encoding == PixelEncoding::Rgb9e5) {
			value = unpackSharedExponent(fields, word);
		} else {
			value = unpackNormalized(fields);
		}
	}
	return outputType == floats ? value : builder.encodeFConvert(outputType, value);
}

}

inline const PixelFormat* findPixelFormat(std::string_view name) {
	for (const auto& format: PixelPackingDetail::formats) {
		if (format.name == name) return &format;
	}
	return nullptr;
}

inline const PixelFormat* findPixelPacking(std::string_view name) {
	for (const auto& format: PixelPackingDetail::formats) {
		if (format.air == name) return &format;
	}
	return nullptr;
}

inline SPIRV::ResultID encodePixelPacking(SPIRV::Builder& builder, const PixelFormat& format, bool pack,
	SPIRV::ResultID value, SPIRV::ResultID inputType, SPIRV::ResultID outputType, bool pixelSrgb) {
	PixelPackingDetail::PixelConversion conversion(builder, format, pixelSrgb);
	return pack ? conversion.pack(value, inputType, outputType)
		: conversion.unpack(value, inputType, outputType);
}

}
