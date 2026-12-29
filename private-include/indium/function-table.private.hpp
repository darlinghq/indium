#pragma once

// Copyright (C) 2026 Lubos Dolezel

#include <indium/function-table.hpp>
#include <indium/linked-functions.hpp>

#include <memory>
#include <string>

namespace Indium {
	class Function;
	class Library;
	class PrivateDevice;
	class PrivateFunction;

	class PrivateFunctionHandle: public FunctionHandle {
	public:
		PrivateFunctionHandle(std::shared_ptr<PrivateDevice> device, const std::string& name);

		virtual std::shared_ptr<Device> device() override;
		virtual FunctionType functionType() const override;
		virtual const std::string& name() const override;
		virtual uint64_t tableValue() const override;

	private:
		std::shared_ptr<PrivateDevice> _device;
		std::string _name;
		uint64_t _tableValue;
	};

	class PrivateVisibleFunctionTable: public VisibleFunctionTable {
	public:
		PrivateVisibleFunctionTable(std::shared_ptr<PrivateDevice> device, const VisibleFunctionTableDescriptor& descriptor);

		virtual std::shared_ptr<Device> device() override;
		virtual size_t functionCount() const override;
		virtual void setFunction(std::shared_ptr<FunctionHandle> function, size_t index) override;
		virtual void setFunctions(const std::vector<std::shared_ptr<FunctionHandle>>& functions, size_t start) override;
		virtual std::shared_ptr<Buffer> buffer() override;

	private:
		std::shared_ptr<PrivateDevice> _device;
		size_t _functionCount;
		std::shared_ptr<Buffer> _buffer;
	};

	/**
	 * The function a compute pipeline of `function` with the linked functions `linked` runs: `function` itself when
	 * its library's translation already is what the pipeline needs, and otherwise a translation of the function alone
	 * with the linked functions (Iridium::translateLinked), with the same specialization. Every linked function has
	 * to be a visible function, and the function's direct calls of visible functions of other libraries have to be
	 * linked. Throws std::invalid_argument when they are not, and std::runtime_error when the translation fails.
	 */
	std::shared_ptr<Function> linkPipelineFunction(const std::shared_ptr<PrivateDevice>& device,
		const std::shared_ptr<Function>& function, const std::shared_ptr<LinkedFunctions>& linked,
		const std::vector<std::shared_ptr<Library>>& dynamicLibraries = {});

	/**
	 * Checks the same for a stage of a render pipeline, which links visible functions of the stage function's own
	 * library only (through the library's translation): throws std::invalid_argument when a linked function is of
	 * another library or the function calls a visible function of another library.
	 */
	void checkRenderLinkedFunctions(const std::shared_ptr<Function>& function, const std::shared_ptr<LinkedFunctions>& linked);

	/**
	 * The handle of `function` for a pipeline of `pipelineFunction` with the linked functions `linked`, or nullptr when
	 * `function` is not in its functions or binary functions.
	 */
	std::shared_ptr<FunctionHandle> linkedFunctionHandle(const std::shared_ptr<PrivateDevice>& device, const std::shared_ptr<LinkedFunctions>& linked, const std::shared_ptr<Function>& function);
};
