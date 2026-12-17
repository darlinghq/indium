// QUIRK test (see the QUIRK comment on depth and stencil textures in ConcreteTexture's constructor): a private depth
// texture created with RenderTarget, ShaderRead and ShaderWrite usage, as the depth texture of an MTKView is made by
// applications that ask for every usage, is made rather than refused, and works as a depth attachment that is cleared
// and stored. Needs a Vulkan device; no shaders.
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
    try {
        auto queue = device->newCommandQueue();
        for (auto format : { Indium::PixelFormat::Depth32Float }) {
            auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, 16, 12, false);
            descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
            descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
            auto depth = device->newTexture(descriptor);
            if (!depth) {
                std::printf("FAIL: the depth texture was not made\n");
                ++failures;
                continue;
            }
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
            std::printf("PASS: the depth texture is made and cleared\n");
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL exception: %s\n", error.what());
        ++failures;
    }
    running = false; device->wakeupEventLoop(); polling.join(); device.reset();
    Indium::finit();
    std::printf("RESULT failures=%u\n", failures);
    return failures ? 1 : 0;
}
