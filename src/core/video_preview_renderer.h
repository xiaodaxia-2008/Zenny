#pragma once

#include "../core/video_editor.h"

#include <Raven.h>

#include <memory>

namespace zenny::gui
{
// Must be called before Rinit_ex so Raven and the preview renderer share the
// same queue lock callbacks.
void prepareVulkanPreview();

// Unified Vulkan preview renderer. It uses Raven's own Vulkan device (so it
// works on every platform Raven supports, with MoltenVK on macOS), converts
// YUV frames in a fragment shader into an offscreen RGBA VkImage and hands
// that image to Raven with zero copies via
// Rvulkan_texture_create_from_image_view
// + Rviewport_set_texture.
class VideoPreviewRenderer final
{
public:
    static std::unique_ptr<VideoPreviewRenderer> create(Rid viewport);
    ~VideoPreviewRenderer();

    VideoPreviewRenderer(const VideoPreviewRenderer &) = delete;
    VideoPreviewRenderer &operator=(const VideoPreviewRenderer &) = delete;

    // Uploads and converts a new frame into the offscreen image, once per
    // frame. Returns false when the frame could not be rendered; the caller
    // then falls back to the CPU RGBA path.
    bool render(const core::VideoPreviewFrame &frame);
    // Detaches the image from the viewport and releases preview resources.
    void clear();
    bool available() const;

private:
    explicit VideoPreviewRenderer(Rid viewport);
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::gui
