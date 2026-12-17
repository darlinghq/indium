// Copyright (C) 2026 Lubos Dolezel
//
// QUIRK test (see the QUIRK comment in ConcreteTexture::downloadRegion): getBytes on a shared Depth32Float texture
// that a render pass cleared reads the depth values. A combined depth/stencil texture is still refused. Needs a
// Vulkan device; no shaders.
#include <indium/indium.hpp>
#include <atomic>
#include <cstdio>
#include <thread>

int main() {
    Indium::init(nullptr, 0, false);
    auto device = Indium::createSystemDefaultDevice();
    if (!device) return 2;
    std::atomic<bool> running{true};
    std::thread polling([&] { while (running) device->pollEvents(UINT64_MAX); });
    unsigned failures = 0;
    auto check = [&](bool condition, const char* what) {
        std::printf("%s: %s\n", condition ? "PASS" : "FAIL", what);
        if (!condition) ++failures;
    };
    try {
        auto queue = device->newCommandQueue();
        auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 16, 12, false);
        descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
        descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
        auto depth = device->newTexture(descriptor);
        check(depth != nullptr, "the shared depth texture is made");
        Indium::RenderPassDescriptor pass {};
        Indium::RenderPassDepthAttachmentDescriptor attachment {};
        attachment.texture = depth;
        attachment.loadAction = Indium::LoadAction::Clear;
        attachment.storeAction = Indium::StoreAction::Store;
        attachment.clearDepth = 0.5;
        pass.depthAttachment = attachment;
        auto command = queue->commandBuffer();
        command->renderCommandEncoder(pass)->endEncoding();
        command->commit();
        command->waitUntilCompleted();

        float one = 0.0f;
        depth->getBytes(Indium::Region { 3, 2, 0, 1, 1, 1 }, 0, &one, 4 * 16);
        check(one == 0.5f, "one texel reads the cleared depth");
        float row[16] = {};
        depth->getBytes(Indium::Region { 0, 5, 0, 16, 1, 1 }, 0, row, sizeof(row));
        bool all = true;
        for (float value : row) all = all && value == 0.5f;
        check(all, "a row reads the cleared depth");

        // negative control: a combined depth/stencil texture has no single texel size
        auto combined = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float_Stencil8, 4, 4, false);
        combined.resourceOptions = Indium::ResourceOptions::StorageModeShared;
        combined.usage = Indium::TextureUsage::RenderTarget;
        auto both = device->newTexture(combined);
        bool refused = false;
        if (both) {
            try {
                float bytes[4];
                both->getBytes(Indium::Region { 0, 0, 0, 1, 1, 1 }, 0, bytes, 16);
            } catch (const std::exception&) {
                refused = true;
            }
        }
        check(both == nullptr || refused, "negative control: a depth/stencil texture is still refused");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL exception: %s\n", error.what());
        ++failures;
    }
    running = false; device->wakeupEventLoop(); polling.join(); device.reset();
    Indium::finit();
    std::printf("RESULT failures=%u\n", failures);
    return failures ? 1 : 0;
}
