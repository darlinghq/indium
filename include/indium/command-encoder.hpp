#pragma once

#include <string>

#include <indium/init.hpp>

namespace Indium {
	class CommandEncoder {
	public:
		virtual ~CommandEncoder() = 0;

		virtual void insertDebugSignpost(const std::string& string) {}
		virtual void pushDebugGroup(const std::string& string) {}
		void insertDebugSignpost(const char* string) {
			if (debugLabelsEnabled()) insertDebugSignpost(std::string(string ? string : ""));
		}
		void pushDebugGroup(const char* string) {
			if (debugLabelsEnabled()) pushDebugGroup(std::string(string ? string : ""));
		}
		virtual void popDebugGroup() {}
		virtual void endEncoding() = 0;
	};
};
