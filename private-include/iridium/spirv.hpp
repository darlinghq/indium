#pragma once

#include <cstddef>

#include <iridium/bits.hpp>

#include <vector>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <optional>
#include <string>

namespace Iridium {
	namespace SPIRV {
		enum class MemoryModel: uint32_t {
			Simple = 0,
			GLSL450 = 1,
			Vulkan = 3,
		};

		enum class AddressingModel: uint32_t {
			Logical = 0,
			Physical32 = 1,
			Physical64 = 2,
			PhysicalStorageBuffer64 = 5348,
		};

		enum class ExecutionModel: uint32_t {
			Vertex = 0,
			TessellationControl = 1,
			TessellationEvaluation = 2,
			Fragment = 4,
			GLCompute = 5,
			TaskEXT = 5364,
			MeshEXT = 5365,
		};

		enum class DecorationType: uint32_t {
			SpecId = 1,
			Block = 2,
			ArrayStride = 6,
			Builtin = 11,
			NoPerspective = 13,
			Flat = 14,
			Patch = 15,
			Centroid = 16,
			Invariant = 18,
			Coherent = 23,
			NonWritable = 24,
			Location = 30,
			Binding = 33,
			DescriptorSet = 34,
			Offset = 35,
			NoContraction = 42,
			InputAttachmentIndex = 43,
			PerPrimitiveEXT = 5271,
			NonUniform = 5300,
		};

		enum class BuiltinID: uint32_t {
			Position = 0,
			PointSize = 1,
			ClipDistance = 3,
			CullDistance = 4,
			VertexID = 5,
			PrimitiveId = 7,
			InvocationId = 8,
			TessLevelOuter = 11,
			TessLevelInner = 12,
			TessCoord = 13,
			Layer = 9,
			ViewportIndex = 10,
			FragCoord = 15,
			FrontFacing = 17,
			PointCoord = 16,
			SampleId = 18,
			SampleMask = 20,
			FragDepth = 22,
			HelperInvocation = 23,
			NumWorkgroups = 24,
			WorkgroupId = 26,
			LocalInvocationId = 27,
			GlobalInvocationId = 28,
			LocalInvocationIndex = 29,
			SubgroupSize = 36,
			NumSubgroups = 38,
			SubgroupId = 40,
			SubgroupLocalInvocationId = 41,
			VertexIndex = 42,
			InstanceIndex = 43,
			BaseVertex = 4424,
			BaseInstance = 4425,
			FragStencilRefEXT = 5014,
			BaryCoordKHR = 5286,
			BaryCoordNoPerspKHR = 5287,
			PrimitivePointIndicesEXT = 5294,
			PrimitiveLineIndicesEXT = 5295,
			PrimitiveTriangleIndicesEXT = 5296,
			CullPrimitiveEXT = 5299,
		};

		enum class StorageClass: uint32_t {
			UniformConstant = 0,
			Input = 1,
			Uniform = 2,
			Output = 3,
			Workgroup = 4,
			Private = 6,
			Function = 7,
			PushConstant = 9,
			Image = 11,
			StorageBuffer = 12,
			TaskPayloadWorkgroupEXT = 5402,
			PhysicalStorageBuffer = 5349,
		};

		enum class Capability: uint32_t {
			Matrix = 0,
			Shader = 1,
			Geometry = 2,
			Tessellation = 3,
			Addresses = 4,
			Float16 = 9,
			Float64 = 10,
			Int64 = 11,
			Int64Atomics = 12,
			Int16 = 22,
			ClipDistance = 32,
			ImageCubeArray = 34,
			SampleRateShading = 35,
			Int8 = 39,
			InputAttachment = 40,
			Sampled1D = 43,
			Image1D = 44,
			SampledCubeArray = 45,
			ImageQuery = 50,
			InterpolationFunction = 52,
			SampledBuffer = 46,
			ImageBuffer = 47,
			GroupNonUniform = 61,
			GroupNonUniformVote = 62,
			GroupNonUniformArithmetic = 63,
			GroupNonUniformBallot = 64,
			GroupNonUniformShuffle = 65,
			GroupNonUniformShuffleRelative = 66,
			GroupNonUniformClustered = 67,
			GroupNonUniformQuad = 68,
			ShaderLayer = 69,
			ShaderViewportIndex = 70,
			ImageMSArray = 48,
			StorageImageReadWithoutFormat = 55,
			StorageImageWriteWithoutFormat = 56,
			SampledImageArrayDynamicIndexing = 29,
			StorageImageArrayDynamicIndexing = 31,
			ShaderNonUniform = 5301,
			SampledImageArrayNonUniformIndexing = 5307,
			StorageImageArrayNonUniformIndexing = 5309,
			PhysicalStorageBufferAddresses = 5347,
			DrawParameters = 4427,
			SampleMaskPostDepthCoverage = 4447,
			StencilExportEXT = 5013,
			Int64ImageEXT = 5016,
			MeshShadingEXT = 5283,
			VulkanMemoryModel = 5345,
			VulkanMemoryModelDeviceScope = 5346,
			AtomicFloat32AddEXT = 6033,
			FragmentBarycentricKHR = 5284,
			FragmentShaderSampleInterlockEXT = 5363,
			FragmentShaderPixelInterlockEXT = 5378,
			DemoteToHelperInvocationEXT = 5379,
		};

		struct Decoration {
			DecorationType type;
			std::vector<uint32_t> arguments;

			bool operator==(const Decoration& other) const;

			bool operator!=(const Decoration& other) const {
				return !(*this == other);
			};
		};
	};
};

template<>
struct std::hash<Iridium::SPIRV::Decoration> {
	size_t operator()(const Iridium::SPIRV::Decoration& decoration) const {
		size_t result = std::hash<Iridium::SPIRV::DecorationType>()(decoration.type);
		for (const auto& argument: decoration.arguments) {
			result = ((result << 1) ^ std::hash<uint32_t>()(argument)) >> 1;
		}
		return result;
	};
};


namespace Iridium {
	namespace SPIRV {
		using ResultID = uint32_t;
		constexpr ResultID ResultIDInvalid = 0;

		enum class ExecutionMode: uint32_t {
			SpacingEqual = 1,
			SpacingFractionalEven = 2,
			SpacingFractionalOdd = 3,
			VertexOrderCw = 4,
			VertexOrderCcw = 5,
			OriginUpperLeft = 7,
			OriginLowerLeft = 8,
			EarlyFragmentTests = 9,
			DepthReplacing = 12,
			DepthGreater = 14,
			DepthLess = 15,
			Triangles = 22,
			Quads = 24,
			OutputVertices = 26,
			OutputPoints = 27,
			OutputLinesEXT = 5269,
			OutputPrimitivesEXT = 5270,
			OutputTrianglesEXT = 5298,
			LocalSizeId = 38,
			PostDepthCoverage = 4446,
			StencilRefReplacingEXT = 5027,
			PixelInterlockOrderedEXT = 5366,
			SampleInterlockOrderedEXT = 5368,
		};

		struct ExecutionModeEntry {
			ExecutionMode mode;
			bool requiresIdOperands;
			std::vector<uint32_t> arguments;
		};

		struct EntryPoint {
			ExecutionModel executionModel;
			ResultID functionID;
			std::string name;
			std::vector<ResultID> referencedGlobalVariables;
			std::vector<ExecutionModeEntry> executionModes;
		};

		enum class Dim: uint32_t {
			e1D = 0,
			e2D,
			e3D,
			eCube,
			eRect,
			eBuffer,
			eSubpassData,
		};

		enum class ImageFormat: uint32_t {
			Unknown = 0,
			Rgba32f,
			Rgba16f,
			R32f,
			Rgba8,
			Rgba8Snorm,
			Rg32f,
			Rg16f,
			R11fG11fB10f,
			R16f,
			Rgba16,
			Rgb10A2,
			Rg16,
			Rg8,
			R16,
			R8,
			Rgba16Snorm,
			Rg16Snorm,
			Rg8Snorm,
			R16Snorm,
			R8Snorm,
			Rgba32i,
			Rgba16i,
			Rgba8i,
			R32i,
			Rg32i,
			Rg16i,
			Rg8i,
			R16i,
			R8i,
			Rgba32ui,
			Rgba16ui,
			Rgba8ui,
			R32ui,
			Rgb10a2ui,
			Rg32ui,
			Rg16ui,
			Rg8ui,
			R16ui,
			R8ui,
			R64ui,
			R64i,
		};

		struct Type {
			// not an enum class on purpose
			enum class BackingType {
				Void,
				Boolean,
				Integer,
				FloatingPoint,
				Structure,
				Vector,
				Matrix,
				Function,
				Pointer,
				RuntimeArray,
				Image,
				Sampler,
				SampledImage,
				Array,
			};

			struct VoidTag {};
			struct BooleanTag {};
			struct IntegerTag {};
			struct FloatTag {};
			struct StructureTag {};
			struct VectorTag {};
			struct MatrixTag {};
			struct FunctionTag {};
			struct PointerTag {};
			struct RuntimeArrayTag {};
			struct ImageTag {};
			struct SamplerTag {};
			struct SampledImageTag {};
			struct ArrayTag {};

			struct Member;

			BackingType backingType = BackingType::Structure;

			size_t scalarWidth = 0;

			bool integerIsSigned = false;

			// used by vector, matrix, array
			size_t entryCount = 0;
			size_t size = 0;
			size_t alignment = 1;

			std::vector<Member> structureMembers;

			StorageClass pointerStorageClass = StorageClass::UniformConstant;

			// used by pointer, vector, matrix, array, image, and sampled image
			ResultID targetType = ResultIDInvalid;

			ResultID functionReturnType = ResultIDInvalid;
			std::vector<ResultID> functionParameterTypes;

			Dim imageDimensionality = Dim::e1D;
			uint8_t imageDepthIndication = 2;
			bool imageIsArrayed = false;
			bool imageIsMultisampled = false;
			uint8_t imageIsSampledIndication = 0;
			ImageFormat imageFormat = ImageFormat::Unknown;
			// informational only; not part of the type's identity, since images that differ only in it
			// have the same SPIR-V encoding and must share one OpTypeImage
			ResultID imageRealSampleTypeID = ResultIDInvalid;

			// Structures and arrays in Private or Function memory must not carry the explicit layout (Offset and
			// ArrayStride decorations) that buffer memory needs, so those are distinct types.
			bool layoutFree = false;

			// For an array whose length is a specialization constant: its SpecId. The entry count is then only what
			// the translation takes the array to hold at most.
			uint32_t arrayLengthSpecializationID = UINT32_MAX;

			// this does NOT need to be considered for equality
			ResultID arrayLengthID = ResultIDInvalid;

			Type() {};
			explicit Type(const VoidTag&):
				backingType(BackingType::Void)
				{};
			explicit Type(const BooleanTag&):
				backingType(BackingType::Boolean)
				{};
			explicit Type(const IntegerTag&, size_t width, bool isSigned):
				backingType(BackingType::Integer),
				scalarWidth(width),
				integerIsSigned(isSigned),
				size((width + 7) / 8),
				alignment(size)
				{};
			explicit Type(const FloatTag&, size_t width):
				backingType(BackingType::FloatingPoint),
				scalarWidth(width),
				size((width + 7) / 8),
				alignment(size)
				{};
			explicit Type(const StructureTag&, std::vector<Member> members, size_t totalSize, size_t structAlignment):
				backingType(BackingType::Structure),
				structureMembers(members),
				size(totalSize),
				alignment(structAlignment)
				{};
			// Builder::declareType derives the layout from the declared component type.
			explicit Type(const VectorTag&, size_t componentCount, ResultID componentType):
				backingType(BackingType::Vector),
				entryCount(componentCount),
				targetType(componentType)
				{};
			explicit Type(const MatrixTag&, size_t columnCount, ResultID entryType, size_t totalSize, size_t matrixAlignment):
				backingType(BackingType::Matrix),
				entryCount(columnCount),
				targetType(entryType),
				size(totalSize),
				alignment(matrixAlignment)
				{};
			explicit Type(const FunctionTag&, ResultID returnType, std::vector<ResultID> parameterTypes, size_t pointerSize):
				backingType(BackingType::Function),
				functionReturnType(returnType),
				functionParameterTypes(parameterTypes),
				size(pointerSize),
				alignment(pointerSize)
				{};
			explicit Type(const PointerTag&, StorageClass storageClass, ResultID targetType, size_t pointerSize):
				backingType(BackingType::Pointer),
				pointerStorageClass(storageClass),
				targetType(targetType),
				size(pointerSize),
				alignment(pointerSize)
				{};
			explicit Type(const RuntimeArrayTag&, ResultID elementType, size_t elementSize, size_t arrayAlignment):
				backingType(BackingType::RuntimeArray),
				targetType(elementType),
				size(0),
				alignment(arrayAlignment)
				{};
			explicit Type(const ImageTag&, ResultID fakeSampleType, ResultID realSampleType, Dim dimensionality, uint8_t depthIndication, bool isArrayed, bool isMultisampled, uint8_t isSampledIndication, ImageFormat format):
				backingType(BackingType::Image),
				targetType(fakeSampleType),
				imageDimensionality(dimensionality),
				imageDepthIndication(depthIndication),
				imageIsArrayed(isArrayed),
				imageIsMultisampled(isMultisampled),
				imageIsSampledIndication(isSampledIndication),
				imageFormat(format),
				imageRealSampleTypeID(realSampleType)
				{};
			explicit Type(const SamplerTag&):
				backingType(BackingType::Sampler)
				{};
			explicit Type(const SampledImageTag&, ResultID sampledImageType):
				backingType(BackingType::SampledImage),
				targetType(sampledImageType)
				{};
			explicit Type(const ArrayTag&, ResultID elementType, size_t elementCount, size_t totalSize, size_t arrayAlignment):
				backingType(BackingType::Array),
				targetType(elementType),
				entryCount(elementCount),
				size(totalSize),
				alignment(arrayAlignment)
				{};

			bool operator==(const Type& other) const;

			bool operator!=(const Type& other) const {
				return !(*this == other);
			};
		};

		struct Type::Member {
			ResultID id;
			size_t offset;
			std::unordered_set<Decoration> decorations;

			bool operator==(const Member& other) const;

			bool operator!=(const Member& other) const {
				return !(*this == other);
			};
		};
	};
};

template<>
struct std::hash<Iridium::SPIRV::Type> {
	size_t operator()(const Iridium::SPIRV::Type& type) const {
		size_t result = std::hash<Iridium::SPIRV::Type::BackingType>()(type.backingType);
		result = ((result << 1) ^ std::hash<size_t>()(type.scalarWidth)) >> 1;
		result = ((result << 1) ^ std::hash<bool>()(type.integerIsSigned)) >> 1;
		result = ((result << 1) ^ std::hash<size_t>()(type.entryCount)) >> 1;
		result = ((result << 1) ^ std::hash<bool>()(type.layoutFree)) >> 1;
		result = ((result << 1) ^ std::hash<uint32_t>()(type.arrayLengthSpecializationID)) >> 1;
		for (const auto& member: type.structureMembers) {
			result = ((result << 1) ^ std::hash<Iridium::SPIRV::ResultID>()(member.id)) >> 1;
			for (const auto& decoration: member.decorations) {
				result = ((result << 1) ^ std::hash<Iridium::SPIRV::Decoration>()(decoration)) >> 1;
			}
		}
		result = ((result << 1) ^ std::hash<uint32_t>()(static_cast<uint32_t>(type.pointerStorageClass))) >> 1;
		result = ((result << 1) ^ std::hash<Iridium::SPIRV::ResultID>()(type.targetType)) >> 1;
		result = ((result << 1) ^ std::hash<Iridium::SPIRV::ResultID>()(type.functionReturnType)) >> 1;
		for (const auto& param: type.functionParameterTypes) {
			result = ((result << 1) ^ std::hash<Iridium::SPIRV::ResultID>()(param)) >> 1;
		}
		result = ((result << 1) ^ std::hash<Iridium::SPIRV::Dim>()(type.imageDimensionality)) >> 1;
		result = ((result << 1) ^ std::hash<uint8_t>()(type.imageDepthIndication)) >> 1;
		result = ((result << 1) ^ std::hash<bool>()(type.imageIsArrayed)) >> 1;
		result = ((result << 1) ^ std::hash<bool>()(type.imageIsMultisampled)) >> 1;
		result = ((result << 1) ^ std::hash<uint8_t>()(type.imageIsSampledIndication)) >> 1;
		result = ((result << 1) ^ std::hash<Iridium::SPIRV::ImageFormat>()(type.imageFormat)) >> 1;
		return result;
	};
};

template<>
struct std::hash<std::pair<uintmax_t, Iridium::SPIRV::ResultID>> {
	size_t operator()(const std::pair<uintmax_t, Iridium::SPIRV::ResultID>& type) const {
		size_t result = std::hash<uintmax_t>()(type.first);
		result = ((result << 1) ^ std::hash<Iridium::SPIRV::ResultID>()(type.second)) >> 1;
		return result;
	};
};

namespace Iridium {
	namespace SPIRV {
		using SpecializationID = uint32_t;
		constexpr SpecializationID SpecializationIDInvalid = UINT32_MAX;

		struct GlobalVariable {
			StorageClass storageClass;
			ResultID typeID;
			ResultID initializer = ResultIDInvalid;
		};

		struct FunctionVariable {
			ResultID typeID;
			ResultID initializer;
		};

		enum class Opcode: uint16_t {
			Nop = 0,
			Undef = 1,
			String = 7,
			Extension = 10,
			ExtInstImport = 11,
			ExtInst = 12,
			MemoryModel = 14,
			EntryPoint = 15,
			ExecutionMode = 16,
			Capability = 17,
			TypeVoid = 19,
			TypeBool = 20,
			TypeInt = 21,
			TypeFloat = 22,
			TypeVector = 23,
			TypeMatrix = 24,
			TypeImage = 25,
			TypeSampler = 26,
			TypeSampledImage = 27,
			TypeArray = 28,
			TypeRuntimeArray = 29,
			TypeStruct = 30,
			TypeOpaque = 31,
			TypePointer = 32,
			TypeFunction = 33,
			ConstantTrue = 41,
			ConstantFalse = 42,
			Constant = 43,
			ConstantComposite = 44,
			ConstantSampler = 45,
			ConstantNull = 46,
			SpecConstantTrue = 48,
			SpecConstantFalse = 49,
			SpecConstant = 50,
			Function = 54,
			FunctionParameter = 55,
			FunctionEnd = 56,
			FunctionCall = 57,
			Variable = 59,
			ImageTexelPointer = 60,
			Load = 61,
			Store = 62,
			AccessChain = 65,
			PtrAccessChain = 67,
			Decorate = 71,
			MemberDecorate = 72,
			VectorExtractDynamic = 77,
			VectorInsertDynamic = 78,
			VectorShuffle = 79,
			CompositeConstruct = 80,
			CompositeExtract = 81,
			CompositeInsert = 82,
			SampledImage = 86,
			ImageSampleImplicitLod = 87,
			ImageSampleExplicitLod = 88,
			ImageSampleDrefImplicitLod = 89,
			ImageSampleDrefExplicitLod = 90,
			ImageFetch = 95,
			ImageGather = 96,
			ImageDrefGather = 97,
			ImageRead = 98,
			ImageWrite = 99,
			ImageQuerySizeLod = 103,
			ImageQuerySize = 104,
			ImageQueryLod = 105,
			ImageQueryLevels = 106,
			ImageQuerySamples = 107,
			ConvertFToU = 109,
			ConvertFToS = 110,
			ConvertSToF = 111,
			ConvertUToF = 112,
			UConvert = 113,
			SConvert = 114,
			FConvert = 115,
			QuantizeToF16 = 116,
			ConvertPtrToU = 117,
			ConvertUToPtr = 120,
			Bitcast = 124,
			BitFieldInsert = 201,
			BitFieldSExtract = 202,
			BitFieldUExtract = 203,
			BitReverse = 204,
			BitCount = 205,
			SNegate = 126,
			FNegate = 127,
			IAdd = 128,
			FAdd = 129,
			ISub = 130,
			FSub = 131,
			IMul = 132,
			FMul = 133,
			UDiv = 134,
			SDiv = 135,
			FDiv = 136,
			UMod = 137,
			SRem = 138,
			SMod = 139,
			FRem = 140,
			FMod = 141,
			Dot = 148,
			Any = 154,
			All = 155,
			IsNan = 156,
			LogicalEqual = 164,
			LogicalNotEqual = 165,
			LogicalOr = 166,
			LogicalAnd = 167,
			LogicalNot = 168,
			Select = 169,
			IEqual = 170,
			INotEqual = 171,
			UGreaterThan = 172,
			SGreaterThan = 173,
			UGreaterThanEqual = 174,
			SGreaterThanEqual = 175,
			ULessThan = 176,
			SLessThan = 177,
			ULessThanEqual = 178,
			SLessThanEqual = 179,
			FOrdEqual = 180,
			FUnordEqual = 181,
			FOrdNotEqual = 182,
			FUnordNotEqual = 183,
			FOrdLessThan = 184,
			FUnordLessThan = 185,
			FOrdGreaterThan = 186,
			FUnordGreaterThan = 187,
			FOrdLessThanEqual = 188,
			FUnordLessThanEqual = 189,
			FOrdGreaterThanEqual = 190,
			FUnordGreaterThanEqual = 191,
			UMulExtended = 151,
			SMulExtended = 152,
			ShiftRightLogical = 194,
			ShiftRightArithmetic = 195,
			ShiftLeftLogical = 196,
			BitwiseOr = 197,
			BitwiseXor = 198,
			BitwiseAnd = 199,
			Not = 200,
			DPdx = 207,
			DPdy = 208,
			Fwidth = 209,
			Phi = 245,
			LoopMerge = 246,
			SelectionMerge = 247,
			Label = 248,
			Branch = 249,
			BranchConditional = 250,
			ControlBarrier = 224,
			MemoryBarrier = 225,
			AtomicLoad = 227,
			AtomicStore = 228,
			AtomicExchange = 229,
			AtomicCompareExchange = 230,
			AtomicIAdd = 234,
			AtomicISub = 235,
			AtomicSMin = 236,
			AtomicUMin = 237,
			AtomicSMax = 238,
			AtomicUMax = 239,
			AtomicAnd = 240,
			AtomicOr = 241,
			AtomicXor = 242,
			AtomicFAddEXT = 6035,
			GroupNonUniformElect = 333,
			GroupNonUniformAll = 334,
			GroupNonUniformAny = 335,
			GroupNonUniformBroadcast = 337,
			GroupNonUniformBroadcastFirst = 338,
			GroupNonUniformBallot = 339,
			GroupNonUniformBallotBitExtract = 341,
			GroupNonUniformShuffle = 345,
			GroupNonUniformShuffleXor = 346,
			GroupNonUniformShuffleUp = 347,
			GroupNonUniformShuffleDown = 348,
			GroupNonUniformIAdd = 349,
			GroupNonUniformFAdd = 350,
			GroupNonUniformIMul = 351,
			GroupNonUniformFMul = 352,
			GroupNonUniformSMin = 353,
			GroupNonUniformUMin = 354,
			GroupNonUniformFMin = 355,
			GroupNonUniformSMax = 356,
			GroupNonUniformUMax = 357,
			GroupNonUniformFMax = 358,
			GroupNonUniformBitwiseAnd = 359,
			GroupNonUniformBitwiseOr = 360,
			GroupNonUniformBitwiseXor = 361,
			GroupNonUniformQuadBroadcast = 365,
			IsHelperInvocationEXT = 5381,
			Kill = 252,
			Return = 253,
			ReturnValue = 254,
			Unreachable = 255,
			ExecutionModeId = 331,
			BeginInvocationInterlockEXT = 5364,
			EndInvocationInterlockEXT = 5365,
			DemoteToHelperInvocationEXT = 5380,
			EmitMeshTasksEXT = 5294,
			SetMeshOutputsEXT = 5295,
		};

		enum class GLSLOpcode: uint16_t {
			Round = 1,
			RoundEven = 2,
			Trunc = 3,
			FAbs = 4,
			SAbs = 5,
			FSign = 6,
			SSign = 7,
			Floor = 8,
			Ceil = 9,
			Fract = 10,
			Radians = 11,
			Degrees = 12,
			Sin = 13,
			Cos = 14,
			Tan = 15,
			Asin = 16,
			Acos = 17,
			Atan = 18,
			Sinh = 19,
			Cosh = 20,
			Tanh = 21,
			Asinh = 22,
			Acosh = 23,
			Atanh = 24,
			Atan2 = 25,
			Pow = 26,
			Exp = 27,
			Log = 28,
			Exp2 = 29,
			Log2 = 30,
			Sqrt = 31,
			InverseSqrt = 32,
			Determinant = 33,
			MatrixInverse = 34,
			Modf = 35,
			ModfStruct = 36,
			FMin = 37,
			UMin = 38,
			SMin = 39,
			FMax = 40,
			UMax = 41,
			SMax = 42,
			FClamp = 43,
			UClamp = 44,
			SClamp = 45,
			FMix = 46,
			Step = 48,
			SmoothStep = 49,
			Fma = 50,
			Frexp = 51,
			FrexpStruct = 52,
			Ldexp = 53,
			PackSnorm4x8 = 54,
			PackUnorm4x8 = 55,
			PackSnorm2x16 = 56,
			PackUnorm2x16 = 57,
			PackHalf2x16 = 58,
			PackDouble2x32 = 59,
			UnpackSnorm2x16 = 60,
			UnpackUnorm2x16 = 61,
			UnpackHalf2x16 = 62,
			UnpackSnorm4x8 = 63,
			UnpackUnorm4x8 = 64,
			UnpackDouble2x32 = 65,
			Length = 66,
			Distance = 67,
			Cross = 68,
			Normalize = 69,
			FaceForward = 70,
			Reflect = 71,
			Refract = 72,
			FindLsb = 73,
			FindILsb = 73,
			FindSMsb = 74,
			FindUMsb = 75,
			InterpolateAtCentroid = 76,
			InterpolateAtSample = 77,
			InterpolateAtOffset = 78,
			NMin = 79,
			NMax = 80,
			NClamp = 81,
		};

		struct FunctionInfo {
			ResultID id;
			std::vector<ResultID> parameterIDs;
		};

		class Builder {
		private:
			struct PrivateFunctionInfo {
				FunctionInfo idInfo;
				ResultID functionType;
				ResultID firstLabel;
				std::unordered_map<ResultID, FunctionVariable> variables;
				std::vector<ResultID> referencedGlobalVariables;
				std::vector<ResultID> calledFunctions;
			};

			DynamicByteWriter _writer;
			std::unordered_map<Type, ResultID> _typeIDs;
			// the constants that are the length of arrays sized by a specialization constant, by SpecId
			std::unordered_map<SpecializationID, ResultID> _arrayLengthConstants;
			std::unordered_map<ResultID, const Type*> _reverseTypeIDs;
			ResultID _currentResultID = 1;
			std::vector<EntryPoint> _entryPoints;
			std::unordered_map<uintptr_t, ResultID> _associatedIDs;
			// associations that hold in the current function only (see associateFunctionResultID)
			std::unordered_map<uintptr_t, ResultID> _functionAssociatedIDs;
			std::unordered_map<ResultID, std::unordered_set<Decoration>> _decorations;
			std::unordered_map<ResultID, GlobalVariable> _globalVariables;
			AddressingModel _addressingModel;
			MemoryModel _memoryModel = MemoryModel::GLSL450;
			DynamicByteWriter _constants;
			std::unordered_map<ResultID, PrivateFunctionInfo> _functionInfos;
			std::unordered_map<ResultID, DynamicByteWriter> _functionWriters;
			PrivateFunctionInfo* _currentFunctionInfo = nullptr;
			DynamicByteWriter* _currentFunctionWriter = nullptr;
			// PHI operands that name a value defined later in the function: (operand offset, value association)
			std::vector<std::pair<size_t, uintptr_t>> _forwardPhiOperands;
			std::unordered_set<Capability> _requiredCapabilities;
			uint8_t _versionMajor = 1;
			uint8_t _versionMinor = 0;
			uint16_t _generatorID = 0;
			uint16_t _generatorVersion = 0;
			std::unordered_map<std::pair<uintmax_t, ResultID>, ResultID> _constantScalars;
			std::unordered_map<ResultID, ResultID> _undefinedValues;
			std::unordered_map<ResultID, ResultID> _nullValues;
			std::unordered_map<ResultID, ResultID> _resultIDTypes;
			std::unordered_set<std::string> _extensions;
			ResultID _debugPrintf = ResultIDInvalid;
			std::vector<std::pair<ResultID, std::string>> _strings;
			ResultID _glslExtInstSet = ResultIDInvalid;

			struct InstructionState {
				size_t position;
				uint16_t opcode;
				DynamicByteWriter* writer;
			};

			void encodeInstructionHeader(DynamicByteWriter& writer, uint16_t wordCount, uint16_t opcode);
			void encodeString(std::string_view string);
			InstructionState beginInstruction(uint16_t opcode, DynamicByteWriter& writer);
			InstructionState beginInstruction(Opcode opcode, DynamicByteWriter& writer);
			void endInstruction(InstructionState&& state);
			void encodeMemoryAccess(ResultID pointer, uint32_t alignment);

			ResultID declareConstantScalarCommon(uintmax_t value, ResultID typeID, bool usesTwoWords, SpecializationID specializationID);

			void ensureGLSLExtInstSet();

			InstructionState beginGLSLInstruction(GLSLOpcode opcode, DynamicByteWriter& writer, ResultID resultTypeID, ResultID resultID);

		public:
			Builder();

			ResultID declareType(const Type& type);
			ResultID lookupType(const Type& type) const;
			std::optional<Type> reverseLookupType(ResultID id) const;

			void setResultType(ResultID result, ResultID type);
			ResultID lookupResultType(ResultID result) const;

			void setAddressingModel(AddressingModel addressingModel);
			void setMemoryModel(MemoryModel memoryModel);
			ResultID memoryScope(uint32_t scope);
			uint32_t memorySemantics(uint32_t semantics) const;
			std::vector<uint32_t> imageOperands(Opcode opcode, size_t mask, std::vector<uint32_t> operands);
			void setVersion(uint8_t major, uint8_t minor);
			void setGeneratorID(uint16_t id, uint16_t version);

			void requireCapability(Capability capability);
			void requireExtension(const std::string& name);

			ResultID reserveResultID();
			ResultID associateResultID(uintptr_t association);
			void associateExistingResultID(ResultID id, uintptr_t association);
			// associates `id` with `association` until endFunction(): for a value shared by functions (a constant
			// of the input) that each function has to compute itself; it takes precedence over other associations
			void associateFunctionResultID(ResultID id, uintptr_t association);
			ResultID lookupResultID(uintptr_t association) const;

			void addEntryPoint(const EntryPoint& entryPoint);
			void addExecutionMode(ResultID functionID, const ExecutionModeEntry& mode);
			ResultID addGlobalVariable(ResultID typeID, StorageClass storageClass, ResultID initializer = ResultIDInvalid);
			// declares a variable in the current function; `typeID` is its pointer type
			ResultID addFunctionVariable(ResultID typeID);
			void addDecoration(ResultID resultID, const Decoration& decoration);
			FunctionInfo declareFunction(ResultID functionType);

			ResultID beginFunction(ResultID id);
			void endFunction();

			template<typename T>
			ResultID declareConstantScalar(T value, SpecializationID specializationID = SpecializationIDInvalid);

			ResultID declareConstantComposite(ResultID typeID, std::vector<ResultID> elements);

			ResultID declareUndefinedValue(ResultID typeID);
			ResultID declareNullValue(ResultID typeID);

			ResultID insertLabel(ResultID id = ResultIDInvalid);
			void referenceGlobalVariable(ResultID id);
			ResultID encodeFunctionCall(ResultID resultTypeID, ResultID function, const std::vector<ResultID>& arguments = {});
			ResultID encodeUConvert(ResultID typeID, ResultID operand);
			ResultID encodeAccessChain(ResultID resultTypeID, ResultID base, std::vector<ResultID> indices, bool asPointer = false);
			ResultID encodeLoad(ResultID resultTypeID, ResultID pointer, uint32_t alignment = 0);
			void encodeStore(ResultID pointer, ResultID object, uint32_t alignment = 0);
			ResultID encodeConvertUToF(ResultID resultTypeID, ResultID operand);
			ResultID encodeArithUnop(Opcode unop, ResultID resultTypeID, ResultID operand);
			ResultID encodeArithBinop(Opcode binop, ResultID resultTypeID, ResultID operand1, ResultID operand2);
			ResultID encodeVectorShuffle(ResultID resultTypeID, ResultID vector1, ResultID vector2, std::vector<uint32_t> components);
			ResultID encodeCompositeInsert(ResultID resultTypeID, ResultID modifiedPart, ResultID compositeToCopyAndModify, std::vector<uint32_t> indices);
			ResultID encodeCompositeExtract(ResultID resultTypeID, ResultID composite, std::vector<uint32_t> indices);
			void encodeReturn(ResultID value = ResultIDInvalid);
			ResultID encodeConvertPtrToU(ResultID resultTypeID, ResultID target);
			ResultID encodeConvertUToPtr(ResultID resultTypeID, ResultID target);
			ResultID encodeBitcast(ResultID resultTypeID, ResultID operand);
			ResultID encodeSampledImage(ResultID resultTypeID, ResultID image, ResultID sampler);
			ResultID encodeImageSampleImplicitLod(ResultID resultTypeID, ResultID sampledImage, ResultID coordinates);
			ResultID encodeFConvert(ResultID resultTypeID, ResultID target);
			ResultID encodeInverseSqrt(ResultID resultTypeID, ResultID target);
			ResultID encodeFClamp(ResultID resultTypeID, ResultID target, ResultID min, ResultID max);
			ResultID encodeFMax(ResultID resultTypeID, ResultID operand1, ResultID operand2);
			ResultID encodePow(ResultID resultTypeID, ResultID base, ResultID exponent);
			ResultID encodeVectorExtractDynamic(ResultID resultTypeID, ResultID vector, ResultID index);
			ResultID encodeVectorInsertDynamic(ResultID resultTypeID, ResultID vector, ResultID component, ResultID index);
			ResultID encodeFOrdLessThan(ResultID operand1, ResultID operand2);
			ResultID encodeFOrdGreaterThan(ResultID operand1, ResultID operand2);
			void encodeBranch(ResultID targetLabel);
			void encodeBranchConditional(ResultID condition, ResultID trueLabel, ResultID falseLabel);
			// `result` is used as the PHI's ID when valid. When `forwardValues[i]` is nonzero, operand i is the value
			// associated with it, which may be defined later in the function; it is filled in by endFunction().
			ResultID encodePhi(ResultID resultTypeID, std::vector<std::pair<ResultID, ResultID>> variablesAndBlocks, ResultID result = ResultIDInvalid, std::vector<uintptr_t> forwardValues = {});
			void encodeSelectionMerge(ResultID mergeBlock);
			void encodeLoopMerge(ResultID mergeBlock, ResultID continueBlock);
			void encodeUnreachable();
			ResultID encodeSqrt(ResultID resultTypeID, ResultID target);
			ResultID encodeTrunc(ResultID resultTypeID, ResultID operand);
			// Emitters for instructions without a dedicated helper; every operand is a result ID or literal word.
			ResultID encodeOp(Opcode opcode, ResultID resultTypeID, const std::vector<uint32_t>& operands);
			void encodeOpWithoutResult(Opcode opcode, const std::vector<uint32_t>& operands);
			ResultID encodeGLSLOp(GLSLOpcode opcode, ResultID resultTypeID, const std::vector<ResultID>& operands);

			void encodeDebugPrint(std::string format, std::vector<ResultID> arguments);

			void* finalize(size_t& outputSize);
		};

		template<> ResultID Builder::declareConstantScalar<bool>(bool value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<uint8_t>(uint8_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<int8_t>(int8_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<uint16_t>(uint16_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<int16_t>(int16_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<uint32_t>(uint32_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<int32_t>(int32_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<uint64_t>(uint64_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<int64_t>(int64_t value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<const Float16*>(const Float16* value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<float>(float value, SpecializationID specializationID);
		template<> ResultID Builder::declareConstantScalar<double>(double value, SpecializationID specializationID);
	};
};
