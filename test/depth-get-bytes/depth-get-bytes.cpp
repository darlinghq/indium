// Copyright (C) 2026 Lubos Dolezel
//
// QUIRK test (see the QUIRK comment in ConcreteTexture::downloadRegion): getBytes on a shared Depth32Float texture
// that a render pass cleared reads the depth values, and so does a combined depth/stencil texture (probe P11).
//
// Also the QUIRK in ConcreteTexture::downloadMultisample: getBytes on a shared multisample depth texture returns the raw
// samples, the samples of a pixel adjacent, with the layout the Mac probe P8 measured. Needs a Vulkan device.
#include <indium/indium.hpp>
#include <atomic>
#include <cstdio>
#include <algorithm>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <vector>
#include "cover-shader.h"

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

        // P11: getBytes of a combined depth/stencil texture writes the depth floats only, 4 bytes a pixel
        auto clearDepth025 = [&](const std::shared_ptr<Indium::Texture>& texture) {
            Indium::RenderPassDescriptor combinedPass {};
            Indium::RenderPassDepthAttachmentDescriptor depthPart {};
            depthPart.texture = texture;
            depthPart.loadAction = Indium::LoadAction::Clear;
            depthPart.storeAction = Indium::StoreAction::Store;
            depthPart.clearDepth = 0.25;
            combinedPass.depthAttachment = depthPart;
            Indium::RenderPassStencilAttachmentDescriptor stencilPart {};
            stencilPart.texture = texture;
            stencilPart.loadAction = Indium::LoadAction::Clear;
            stencilPart.storeAction = Indium::StoreAction::Store;
            stencilPart.clearStencil = 0x5A;
            combinedPass.stencilAttachment = stencilPart;
            auto clearCommand = queue->commandBuffer();
            clearCommand->renderCommandEncoder(combinedPass)->endEncoding();
            clearCommand->commit();
            clearCommand->waitUntilCompleted();
        };
        // the floats that a 2x1 read wrote into 16 floats filled with -7, and whether the rest is untouched
        auto writtenFloats = [](const std::vector<float>& floats) {
            size_t written = 0;
            while (written < floats.size() && floats[written] != -7.0f) ++written;
            bool restUntouched = true;
            for (size_t i = written; i < floats.size(); ++i) restUntouched = restUntouched && floats[i] == -7.0f;
            return restUntouched ? written : floats.size() + 1;
        };
        auto combined = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float_Stencil8, 4, 4, false);
        combined.resourceOptions = Indium::ResourceOptions::StorageModeShared;
        combined.usage = Indium::TextureUsage::RenderTarget;
        auto both = device->newTexture(combined);
        check(both != nullptr, "the shared depth/stencil texture is made");
        if (both) {
            clearDepth025(both);
            for (size_t bytesPerRow : { 8, 16 }) {
                std::vector<float> floats(16, -7.0f);
                both->getBytes(Indium::Region::make2D(0, 0, 2, 1), 0, floats.data(), bytesPerRow);
                bool depths = floats[0] == 0.25f && floats[1] == 0.25f;
                check(depths && writtenFloats(floats) == 2, "a depth/stencil read writes two floats of depth for 2x1 (P11)");
            }
        }

        // a shared multisample depth texture: draw depth 0.25 over a clear of 1.0 and read the samples back
        for (auto format : { Indium::PixelFormat::Depth32Float, Indium::PixelFormat::Depth32Float_Stencil8 }) {
            const char* name = format == Indium::PixelFormat::Depth32Float ? "Depth32Float" : "Depth32Float_Stencil8";
            constexpr size_t size = 4, samples = 4, rowFloats = size * samples;
            auto msDescriptor = Indium::TextureDescriptor::texture2DDescriptor(format, size, size, false);
            msDescriptor.textureType = Indium::TextureType::e2DMultisample;
            msDescriptor.sampleCount = samples;
            msDescriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
            msDescriptor.usage = Indium::TextureUsage::RenderTarget;
            auto msaa = device->newTexture(msDescriptor);
            check(msaa != nullptr, "a shared multisample depth texture is made");
            if (!msaa) throw std::runtime_error("no shared multisample depth texture");
            const bool combinedFormat = format == Indium::PixelFormat::Depth32Float_Stencil8;

            Indium::LibraryReflection reflection;
            reflection.functions["main"].functionType = Indium::FunctionType::Vertex;
            auto library = device->newLibrary(cover_shader, cover_shader_len, reflection);
            Indium::RenderPipelineDescriptor pipelineDescriptor {};
            pipelineDescriptor.vertexFunction = library->newFunction("main");
            pipelineDescriptor.rasterSampleCount = samples;
            pipelineDescriptor.depthAttachmentPixelFormat = format;
            if (combinedFormat) pipelineDescriptor.stencilAttachmentPixelFormat = format;
            auto pipeline = device->newRenderPipelineState(pipelineDescriptor);
            Indium::DepthStencilDescriptor depthDescriptor {};
            depthDescriptor.depthCompareFunction = Indium::CompareFunction::Always;
            depthDescriptor.depthWriteEnabled = true;
            auto writeDepth = device->newDepthStencilState(depthDescriptor);

            // the first vertex of the triangles that cover the whole target, its left half, and half of it diagonally
            for (auto [firstVertex, vertexCount, label] : { std::tuple<unsigned, unsigned, const char*> { 0, 3, "full" }, { 3, 6, "left half" }, { 9, 3, "diagonal" } }) {
                Indium::RenderPassDescriptor msPass {};
                Indium::RenderPassDepthAttachmentDescriptor msAttachment {};
                msAttachment.texture = msaa;
                msAttachment.loadAction = Indium::LoadAction::Clear;
                msAttachment.storeAction = Indium::StoreAction::Store;
                msAttachment.clearDepth = 1.0;
                msPass.depthAttachment = msAttachment;
                if (combinedFormat) {
                    Indium::RenderPassStencilAttachmentDescriptor stencil {};
                    stencil.texture = msaa;
                    stencil.loadAction = Indium::LoadAction::Clear;
                    stencil.storeAction = Indium::StoreAction::Store;
                    stencil.clearStencil = 0x5A;
                    msPass.stencilAttachment = stencil;
                }
                auto msCommand = queue->commandBuffer();
                auto encoder = msCommand->renderCommandEncoder(msPass);
                encoder->setRenderPipelineState(pipeline);
                encoder->setDepthStencilState(writeDepth);
                encoder->drawPrimitives(Indium::PrimitiveType::Triangle, firstVertex, vertexCount);
                encoder->endEncoding();
                msCommand->commit();
                msCommand->waitUntilCompleted();

                std::vector<float> dense(size * rowFloats, -7.0f);
                msaa->getBytes(Indium::Region::make2D(0, 0, size, size), 0, dense.data(), rowFloats * sizeof(float));
                char what[128];
                bool onlyDepths = true;
                size_t covered = 0, mixed = 0;
                for (size_t pixel = 0; pixel < size * size; ++pixel) {
                    size_t quarter = 0;
                    for (size_t sample = 0; sample < samples; ++sample) {
                        float value = dense[pixel * samples + sample];
                        onlyDepths = onlyDepths && (value == 0.25f || value == 1.0f);
                        quarter += value == 0.25f;
                    }
                    covered += quarter == samples;
                    mixed += quarter != 0 && quarter != samples;
                }
                std::snprintf(what, sizeof(what), "%s %s: every sample is the clear or the drawn depth", name, label);
                check(onlyDepths, what);
                std::snprintf(what, sizeof(what), "%s %s: the covered pixels (%zu of 16) and mixed ones (%zu) are as drawn", name, label, covered, mixed);
                if (firstVertex == 0) {
                    check(covered == 16 && mixed == 0, what);

                    // P11: a 2x1 read of four samples writes eight floats, whatever the format
                    std::vector<float> two(16, -7.0f);
                    msaa->getBytes(Indium::Region::make2D(0, 0, 2, 1), 0, two.data(), 2 * samples * sizeof(float));
                    bool eight = writtenFloats(two) == 8;
                    for (size_t i = 0; i < 8; ++i) eight = eight && two[i] == 0.25f;
                    std::snprintf(what, sizeof(what), "%s: a 2x1 read of four samples writes eight floats of depth (P11)", name);
                    check(eight, what);

                    if (combinedFormat) {
                        // negative control: a stencil view is refused (a Mac writes stencil bytes, which are not read here)
                        auto stencilView = msaa->newTextureView(Indium::PixelFormat::X32_Stencil8);
                        bool refusedView = stencilView == nullptr;
                        std::vector<unsigned char> untouched(64, 0xEE);
                        if (stencilView) {
                            try {
                                stencilView->getBytes(Indium::Region::make2D(0, 0, 2, 1), 0, untouched.data(), 8);
                            } catch (const std::exception&) {
                                refusedView = true;
                            }
                        }
                        bool unchanged = true;
                        for (unsigned char byte : untouched) unchanged = unchanged && byte == 0xEE;
                        check(refusedView && unchanged, "negative control: getBytes on a stencil view of the multisample texture throws and writes nothing");
                    }
                } else if (firstVertex == 3) {
                    // pixel-major: pixels 0 and 1 of each row are all 0.25, pixels 2 and 3 all 1.0
                    bool layout = covered == 8 && mixed == 0;
                    for (size_t y = 0; y < size; ++y) {
                        for (size_t sample = 0; sample < samples; ++sample) {
                            layout = layout && dense[y * rowFloats + 1 * samples + sample] == 0.25f && dense[y * rowFloats + 2 * samples + sample] == 1.0f;
                        }
                    }
                    check(layout, what);
                } else {
                    // a diagonal edge cuts pixels, whose samples keep their own values
                    check(covered > 0 && mixed > 0 && covered + mixed < 16, what);

                    // the rows of the Mac probe P8, case 3b (a diagonal triangle), verbatim: the samples of a pixel adjacent
                    static const float probe[size * rowFloats] = {
                        1, 1, 0.25f, 0.25f, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                        0.25f, 0.25f, 0.25f, 0.25f, 1, 1, 0.25f, 0.25f, 1, 1, 1, 1, 1, 1, 1, 1,
                        0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 1, 1, 0.25f, 0.25f, 1, 1, 1, 1,
                        0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 1, 1, 0.25f, 0.25f };
                    check(std::equal(dense.begin(), dense.end(), probe), "the diagonal samples are P8's, in P8's order");

                    // bytesPerRow of a pixel's samples: each row of the region is the first pixel's samples of its row
                    // the last row is written whole, after the stride of the rows before it
                    std::vector<float> overlap((size - 1) * samples + rowFloats, -7.0f);
                    msaa->getBytes(Indium::Region::make2D(0, 0, size, size), 0, overlap.data(), samples * sizeof(float));
                    bool rows = true;
                    for (size_t y = 0; y < size; ++y) {
                        for (size_t sample = 0; sample < samples; ++sample) {
                            rows = rows && overlap[y * samples + sample] == dense[y * rowFloats + sample];
                        }
                    }
                    check(rows, "a small bytesPerRow overlaps the rows and still advances by it");

                    // a region with an origin and a padded row
                    std::vector<float> part(2 * (rowFloats + 3), -7.0f);
                    msaa->getBytes(Indium::Region::make2D(1, 2, 2, 2), 0, part.data(), (2 * samples + 3) * sizeof(float));
                    bool region = true;
                    for (size_t y = 0; y < 2; ++y) {
                        for (size_t i = 0; i < 2 * samples; ++i) {
                            region = region && part[y * (2 * samples + 3) + i] == dense[(2 + y) * rowFloats + 1 * samples + i];
                        }
                        for (size_t i = 2 * samples; i < 2 * samples + 3 && y == 0; ++i) {
                            region = region && part[i] == -7.0f;
                        }
                    }
                    check(region, "a region with an origin and a padded row");
                }
            }

            // replaceRegion is refused, as it is on a private multisample texture
            bool refused = false;
            try {
                float one = 0.5f;
                msaa->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, &one, sizeof(one));
            } catch (const std::exception&) {
                refused = true;
            }
            check(refused, "negative control: replaceRegion on a multisample texture is refused");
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
