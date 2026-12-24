#pragma once

// Copyright (C) 2026 Lubos Dolezel

#include <indium/base.hpp>
#include <indium/types.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Indium {
	class Buffer;
	class Device;

	/**
	 * A visible function as a pipeline can call it through a function table (MTLFunctionHandle). A pipeline gives one
	 * for each function in its linked functions.
	 */
	class FunctionHandle {
	public:
		virtual ~FunctionHandle() = 0;

		virtual std::shared_ptr<Device> device() = 0;
		virtual FunctionType functionType() const = 0;
		virtual const std::string& name() const = 0;

		/** What a function table entry holds for the function (Iridium::visibleFunctionAddress of its name). */
		virtual uint64_t tableValue() const = 0;
	};

	struct VisibleFunctionTableDescriptor {
		size_t functionCount = 0;
	};

	/**
	 * A table of visible functions that a function calls through (MTLVisibleFunctionTable, visible_function_table in
	 * the Metal Shading Language). Its entries are in a buffer of 8 bytes per function, which an encoder binds like any
	 * buffer at the index of the function's table argument. An entry that is not set names no function.
	 */
	class VisibleFunctionTable {
	public:
		virtual ~VisibleFunctionTable() = 0;

		virtual std::shared_ptr<Device> device() = 0;
		virtual size_t functionCount() const = 0;

		/** Sets entry `index` to `function`, or to no function for nullptr. Does nothing for an index past the end. */
		virtual void setFunction(std::shared_ptr<FunctionHandle> function, size_t index) = 0;
		/** Sets the entries from `start` on to `functions`, in order. */
		virtual void setFunctions(const std::vector<std::shared_ptr<FunctionHandle>>& functions, size_t start) = 0;

		/** The buffer that holds the entries, which an encoder binds for the table. */
		virtual std::shared_ptr<Buffer> buffer() = 0;
	};
};
