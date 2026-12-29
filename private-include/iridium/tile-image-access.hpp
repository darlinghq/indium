// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <iridium/spirv.hpp>

namespace Iridium::AIR {
	// Keep the guard in a separate function so AIR phi predecessors stay intact.
	inline void emitTileImageAccess(SPIRV::Builder& builder, const SPIRV::FunctionInfo& function,
		SPIRV::ResultID coordinateType, SPIRV::ResultID texelType, bool write)
	{
		using namespace SPIRV;
		auto entry = builder.beginFunction(function.id);
		auto image = function.parameterIDs[0];
		auto coordinate = function.parameterIDs[1];
		auto uintType = builder.reverseLookupType(coordinateType)->targetType;
		auto boolType = builder.declareType(Type(Type::BooleanTag {}));
		builder.requireCapability(Capability::ImageQuery);
		auto size = builder.encodeOp(Opcode::ImageQuerySize, coordinateType, { image });
		auto x = builder.encodeCompositeExtract(uintType, coordinate, { 0 });
		auto width = builder.encodeCompositeExtract(uintType, size, { 0 });
		auto xInside = builder.encodeOp(Opcode::ULessThan, boolType, { x, width });
		auto y = builder.encodeCompositeExtract(uintType, coordinate, { 1 });
		auto height = builder.encodeCompositeExtract(uintType, size, { 1 });
		auto yInside = builder.encodeOp(Opcode::ULessThan, boolType, { y, height });
		auto inside = builder.encodeOp(Opcode::LogicalAnd, boolType, { xInside, yInside });
		auto access = builder.reserveResultID();
		auto merge = builder.reserveResultID();
		builder.encodeSelectionMerge(merge);
		builder.encodeBranchConditional(inside, access, merge);
		builder.insertLabel(access);
		ResultID texel = ResultIDInvalid;
		if (write) {
			builder.encodeOpWithoutResult(Opcode::ImageWrite, { image, coordinate, function.parameterIDs[2] });
		} else {
			texel = builder.encodeOp(Opcode::ImageRead, texelType, { image, coordinate });
		}
		builder.encodeBranch(merge);
		builder.insertLabel(merge);
		if (!write) {
			texel = builder.encodePhi(texelType, { { builder.declareNullValue(texelType), entry }, { texel, access } });
		}
		builder.encodeReturn(texel);
		builder.endFunction();
	}
}
