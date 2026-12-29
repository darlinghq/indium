// SPDX-FileCopyrightText: 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#include <indium/indium.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/blit-command-encoder.private.hpp>
#include <indium/render-command-encoder.private.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <thread>

using namespace Indium;

static void require(bool result, const char* message)
{
	if (!result) {
		std::fprintf(stderr, "FAIL %s\n", message);
		std::exit(1);
	}
}

static bool hasRoot(const std::vector<std::shared_ptr<Texture>>& roots, const std::shared_ptr<Texture>& texture)
{
	return std::find(roots.begin(), roots.end(), texture) != roots.end();
}

int main()
{
	Indium::init(nullptr, 0, false);
	{
		auto device = createSystemDefaultDevice();
		if (!device)
			return 77;
		std::atomic<bool> polling { true };
		std::thread poller([&] {
			while (polling.load())
				device->pollEvents(10000000);
		});
		auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, 4, 4, false);
		descriptor.usage = TextureUsage::RenderTarget | TextureUsage::ShaderRead;
		auto target = device->newTexture(descriptor);
		auto direct = device->newTexture(descriptor);
		auto declared = device->newTexture(descriptor);
		auto sync = device->newTexture(descriptor);
		auto copied = device->newTexture(descriptor);
		auto view = target->newTextureView(PixelFormat::RGBA8Unorm);
		auto sameRoot = target->newTextureView(PixelFormat::RGBA8Unorm);
		require(view && sameRoot && view != sameRoot && view->parentTexture() == target && sameRoot->parentTexture() == target,
			"two distinct views alias the source texture");

		auto queue = device->newCommandQueue();
		auto cb = std::static_pointer_cast<PrivateCommandBuffer>(queue->commandBuffer());
		auto gate = device->newSharedEvent();
		require(gate != nullptr, "a shared event is available to hold execution");
		cb->encodeWaitForEvent(gate, 1);
		RenderPassDescriptor pass;
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = view;
		pass.colorAttachments[0].loadAction = LoadAction::Clear;
		pass.colorAttachments[0].storeAction = StoreAction::Store;
		pass.colorAttachments[0].clearColor = ClearColor(1, 0, 0, 1);

		// Record two sibling encoders on different threads, then replay into the normal render pass.
		auto parallel = cb->parallelRenderCommandEncoder(pass);
		auto first = parallel->renderCommandEncoder();
		auto second = parallel->renderCommandEncoder();
		std::thread a([&] {
			first->setFragmentTexture(direct, 0);
			first->endEncoding();
		});
		std::thread b([&] {
			second->useResource(declared, ResourceUsage::Read);
			second->setVertexTexture(sameRoot, 0);
			second->endEncoding();
		});
		a.join();
		b.join();
		parallel->endEncoding();
		const auto rendered = cb->copyReferencedTextureRoots();
		require(rendered && rendered->size() == 3 && hasRoot(*rendered, target) && hasRoot(*rendered, direct) && hasRoot(*rendered, declared),
			"parallel render replay captures direct and declared textures");
		require(!hasRoot(*rendered, view) && !hasRoot(*rendered, sameRoot), "the two views are represented by one root");
		puts("PASS parallel render replay captures attachment views, direct bindings and declared root textures");

		auto blit = std::static_pointer_cast<PrivateBlitCommandEncoder>(cb->blitCommandEncoder());
		blit->synchronize(sync);
		blit->copy(sameRoot, copied);
		blit->endEncoding();
		require(blit->readOnlyTextures().size() == 1 && blit->readOnlyTextures().front() == sameRoot, "the old blit access list is preserved");
		const auto captured = cb->copyReferencedTextureRoots();
		require(captured && captured->size() == 5 && hasRoot(*captured, target) && hasRoot(*captured, copied) && hasRoot(*captured, sync),
			"copy source, destination and synchronize roots are captured");
		puts("PASS texture copies and synchronize are captured without changing the existing blit access list");
		cb->commit();
		std::thread snapshot([&] {
			const auto waiting = cb->copyReferencedTextureRoots();
			require(waiting && waiting->size() == 5 && hasRoot(*waiting, target), "the census remains available while the queue waits");
		});
		snapshot.join();
		gate->setSignaledValue(1);
		cb->waitUntilCompleted();
		require(cb->copyReferencedTextureRoots().value().empty(), "retirement clears the census");

		uint32_t pixels[16] {};
		copied->getBytes(Region::make2D(0, 0, 4, 4), 0, pixels, 4 * sizeof(uint32_t));
		for (uint32_t pixel: pixels)
			require(pixel == 0xff0000ffu, "the GPU copied the rendered red texel");
		puts("PASS roots remained available while execution waited on an event; GPU clear and copy produced the expected pixels");

		{
			auto dropping = std::static_pointer_cast<PrivateCommandBuffer>(queue->commandBuffer());
			auto declaration = dropping->computeCommandEncoder();
			auto temporary = device->newTexture(descriptor);
			std::weak_ptr<Texture> weak = temporary;
			declaration->useResource(temporary, ResourceUsage::Read);
			declaration->endEncoding();
			require(dropping->copyReferencedTextureRoots().value().size() == 1, "the declaration is captured without a direct binding");
			temporary.reset();
			// The GPU may still read what was declared, so the command buffer keeps it.
			const auto declared = dropping->copyReferencedTextureRoots();
			require(!weak.expired() && declared && declared->size() == 1, "a declared texture lives as long as its command buffer");
			puts("PASS a declared texture stays alive and in the snapshot after its owner let go of it");
		}

		first.reset();
		second.reset();
		parallel.reset();
		blit.reset();
		cb.reset();
		queue.reset();
		polling.store(false);
		poller.join();
	}
	Indium::finit();
	return 0;
}
