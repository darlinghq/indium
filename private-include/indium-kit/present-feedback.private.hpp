// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <indium-kit/layer.hpp>

#include <algorithm>
#include <chrono>
#include <utility>

namespace IndiumKit {
	using PresentClock = std::chrono::steady_clock;
	constexpr auto presentWaitInterval = std::chrono::milliseconds(500);

	template<typename Wait>
	VkResult waitForDisplay(PresentClock::time_point expires, Wait wait) {
		using namespace std::chrono;
		const auto slice = duration_cast<nanoseconds>(milliseconds(4));
		VkResult result;
		do {
			auto remaining = duration_cast<nanoseconds>(expires - PresentClock::now());
			auto timeout = std::clamp(remaining, nanoseconds::zero(), slice);
			result = wait(static_cast<uint64_t>(timeout.count()));
		} while (result == VK_TIMEOUT && PresentClock::now() < expires);
		return result;
	}

	// WSI can keep its images while a surface is unmapped. Use an ordinary
	// texture so rendering can continue without taking ownership of those images.
	class UndisplayedDrawable final: public Drawable {
		std::shared_ptr<Indium::Texture> _texture;
		std::function<void(bool)> _callback;

	public:
		explicit UndisplayedDrawable(std::shared_ptr<Indium::Texture> texture): _texture(std::move(texture)) {}

		std::shared_ptr<Indium::Texture> texture() override { return _texture; }

		void setPresentCallback(std::function<void(bool)> callback) override {
			_callback = std::move(callback);
		}

		void present() override {
			auto callback = std::exchange(_callback, {});
			if (callback) {
				callback(false);
			}
		}
	};
};
