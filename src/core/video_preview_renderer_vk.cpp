#include "video_preview_renderer.h"
#include "video_preview_shaders.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace zenny::gui
{
namespace
{
std::mutex g_vulkanQueueMutex;
bool g_queueLockInstalled = false;

void queueLockCallback(void *)
{
    g_vulkanQueueMutex.lock();
}

void queueUnlockCallback(void *)
{
    g_vulkanQueueMutex.unlock();
}

struct PushConstants
{
    float meta[4];
    float fit[4];
};

constexpr std::uint32_t kOffscreenFormat = VK_FORMAT_R8G8B8A8_UNORM;

uint32_t findMemoryType(vk::PhysicalDevice physical, std::uint32_t typeBits,
                        vk::MemoryPropertyFlags required,
                        vk::MemoryPropertyFlags preferred = {})
{
    const auto properties = physical.getMemoryProperties();
    std::uint32_t fallback = ~0u;
    for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) == 0) {
            continue;
        }
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & required) != required) {
            continue;
        }
        if ((flags & preferred) == preferred) {
            return i;
        }
        if (fallback == ~0u) {
            fallback = i;
        }
    }
    return fallback;
}

struct ImageResource
{
    vk::Image image;
    vk::DeviceMemory memory;
    vk::ImageView view;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    vk::Format format = vk::Format::eUndefined;
};

struct StagingBuffer
{
    vk::Buffer buffer;
    vk::DeviceMemory memory;
    void *mapped = nullptr;
    vk::DeviceSize size = 0;
    bool coherent = true;
};
} // namespace

void prepareVulkanPreview()
{
    if (g_queueLockInstalled) {
        return;
    }
    g_queueLockInstalled = true;
    Rvulkan_set_queue_lock_callbacks(&queueLockCallback, &queueUnlockCallback,
                                     nullptr);
}

struct VideoPreviewRenderer::Impl
{
    Rid viewport = R_INVALID_ID;
    vk::Instance instance;
    vk::PhysicalDevice physical;
    vk::Device device;
    vk::Queue queue;
    std::uint32_t queueFamily = 0;

    vk::Sampler sampler;
    vk::DescriptorSetLayout descriptorSetLayout;
    vk::DescriptorPool descriptorPool;
    vk::DescriptorSet descriptorSet;
    vk::PipelineLayout pipelineLayout;
    vk::RenderPass renderPass;
    vk::Pipeline pipeline;
    vk::CommandPool commandPool;
    vk::CommandBuffer commandBuffer;
    vk::Fence fence;
    bool submitted = false;

    ImageResource target;
    vk::Framebuffer framebuffer;
    ImageResource yImage;
    ImageResource uImage;
    ImageResource vImage;
    StagingBuffer staging;
    bool uploadedOnce = false;

    Rid ravenTexture = R_INVALID_ID;
    int targetWidth = 0;
    int targetHeight = 0;
    bool initialized = false;
    bool failed = false;

    ~Impl()
    {
        destroy();
    }

    void waitOffscreen()
    {
        if (!submitted || !device) {
            return;
        }
        try {
            (void)device.waitForFences(1, &fence, VK_TRUE, UINT64_MAX);
            (void)device.resetFences(1, &fence);
        }
        catch (...) {
        }
        submitted = false;
    }

    void destroyImage(ImageResource &resource)
    {
        if (!device) {
            return;
        }
        if (resource.view) {
            device.destroyImageView(resource.view);
        }
        if (resource.image) {
            device.destroyImage(resource.image);
        }
        if (resource.memory) {
            device.freeMemory(resource.memory);
        }
        resource = {};
    }

    void destroyStaging()
    {
        if (staging.mapped && staging.memory) {
            try {
                device.unmapMemory(staging.memory);
            }
            catch (...) {
            }
        }
        if (staging.buffer) {
            device.destroyBuffer(staging.buffer);
        }
        if (staging.memory) {
            device.freeMemory(staging.memory);
        }
        staging = {};
    }

    void clear()
    {
        if (!initialized && !device) {
            return;
        }
        if (viewport != R_INVALID_ID) {
            Rviewport_set_texture(viewport, R_INVALID_ID);
        }
        waitOffscreen();
        if (ravenTexture != R_INVALID_ID) {
            Rtexture_destroy(ravenTexture);
            ravenTexture = R_INVALID_ID;
        }
        destroyImage(yImage);
        destroyImage(uImage);
        destroyImage(vImage);
        destroyStaging();
        if (framebuffer) {
            device.destroyFramebuffer(framebuffer);
            framebuffer = nullptr;
        }
        destroyImage(target);
        targetWidth = 0;
        targetHeight = 0;
        uploadedOnce = false;
    }

    void destroy()
    {
        if (!device) {
            return;
        }
        try {
            clear();
            if (pipeline) {
                device.destroyPipeline(pipeline);
                pipeline = nullptr;
            }
            if (renderPass) {
                device.destroyRenderPass(renderPass);
                renderPass = nullptr;
            }
            if (pipelineLayout) {
                device.destroyPipelineLayout(pipelineLayout);
                pipelineLayout = nullptr;
            }
            if (descriptorPool) {
                device.destroyDescriptorPool(descriptorPool);
                descriptorPool = nullptr;
            }
            if (descriptorSetLayout) {
                device.destroyDescriptorSetLayout(descriptorSetLayout);
                descriptorSetLayout = nullptr;
            }
            if (sampler) {
                device.destroySampler(sampler);
                sampler = nullptr;
            }
            if (fence) {
                device.destroyFence(fence);
                fence = nullptr;
            }
            if (commandPool) {
                device.destroyCommandPool(commandPool);
                commandPool = nullptr;
            }
        }
        catch (...) {
        }
        initialized = false;
        device = nullptr;
        physical = nullptr;
        instance = nullptr;
        queue = nullptr;
    }

    std::expected<ImageResource, std::string>
    createImage(std::uint32_t width, std::uint32_t height, vk::Format format,
                vk::ImageUsageFlags usage)
    {
        ImageResource resource;
        resource.width = width;
        resource.height = height;
        resource.format = format;
        try {
            const vk::ImageCreateInfo imageInfo(
                vk::ImageCreateFlags{}, vk::ImageType::e2D, format,
                vk::Extent3D{width, height, 1}, 1, 1,
                vk::SampleCountFlagBits::e1, vk::ImageTiling::eOptimal, usage,
                vk::SharingMode::eExclusive, 0, nullptr,
                vk::ImageLayout::eUndefined);
            resource.image = device.createImage(imageInfo);
            const auto requirements =
                device.getImageMemoryRequirements(resource.image);
            const std::uint32_t memoryIndex =
                findMemoryType(physical, requirements.memoryTypeBits,
                               vk::MemoryPropertyFlagBits::eDeviceLocal);
            if (memoryIndex == ~0u) {
                destroyImage(resource);
                return std::unexpected("no device local Vulkan memory type");
            }
            const vk::MemoryAllocateInfo allocation(requirements.size,
                                                    memoryIndex);
            resource.memory = device.allocateMemory(allocation);
            device.bindImageMemory(resource.image, resource.memory, 0);
            const vk::ImageViewCreateInfo viewInfo(
                {}, resource.image, vk::ImageViewType::e2D, format,
                vk::ComponentMapping{},
                vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1,
                                          0, 1});
            resource.view = device.createImageView(viewInfo);
            return resource;
        }
        catch (const std::exception &error) {
            destroyImage(resource);
            return std::unexpected(error.what());
        }
    }

    std::expected<void, std::string> ensureTarget(int width, int height)
    {
        if (width <= 0 || height <= 0) {
            return std::unexpected("viewport has no size");
        }
        if (target.image && targetWidth == width && targetHeight == height) {
            return {};
        }
        waitOffscreen();
        ImageResource next;
        auto created = createImage(static_cast<std::uint32_t>(width),
                                   static_cast<std::uint32_t>(height),
                                   static_cast<vk::Format>(kOffscreenFormat),
                                   vk::ImageUsageFlagBits::eColorAttachment |
                                       vk::ImageUsageFlagBits::eSampled);
        if (!created) {
            return std::unexpected(created.error());
        }
        next = *created;
        vk::Framebuffer newFramebuffer;
        try {
            const vk::FramebufferCreateInfo framebufferInfo(
                {}, renderPass, 1, &next.view,
                static_cast<std::uint32_t>(width),
                static_cast<std::uint32_t>(height), 1);
            newFramebuffer = device.createFramebuffer(framebufferInfo);
        }
        catch (const std::exception &error) {
            destroyImage(next);
            return std::unexpected(error.what());
        }
        ImageResource previous = target;
        vk::Framebuffer previousFramebuffer = framebuffer;
        target = next;
        framebuffer = newFramebuffer;
        targetWidth = width;
        targetHeight = height;

        if (ravenTexture == R_INVALID_ID) {
            ravenTexture = Rvulkan_texture_create_from_image_view(
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(
                    static_cast<VkImageView>(target.view))),
                0, width, height);
            if (ravenTexture == R_INVALID_ID) {
                if (previousFramebuffer) {
                    device.destroyFramebuffer(previousFramebuffer);
                }
                destroyImage(previous);
                return std::unexpected("cannot wrap Vulkan preview image");
            }
            Rviewport_set_texture(viewport, ravenTexture);
        }
        else {
            Rvulkan_texture_set_image_view(
                ravenTexture,
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(
                    static_cast<VkImageView>(target.view))),
                0, width, height);
        }
        if (previousFramebuffer) {
            device.destroyFramebuffer(previousFramebuffer);
        }
        destroyImage(previous);
        return {};
    }

    std::expected<void, std::string>
    ensureTextures(const core::VideoPreviewFrame &frame)
    {
        const bool nv12 = frame.format == core::PreviewPixelFormat::Nv12;
        const std::uint32_t yWidth = static_cast<std::uint32_t>(frame.width);
        const std::uint32_t yHeight = static_cast<std::uint32_t>(frame.height);
        const std::uint32_t chromaWidth = nv12 ? yWidth / 2 : (yWidth + 1) / 2;
        const std::uint32_t chromaHeight =
            nv12 ? yHeight / 2 : (yHeight + 1) / 2;
        const vk::Format uFormat =
            nv12 ? vk::Format::eR8G8Unorm : vk::Format::eR8Unorm;
        const bool changed = !yImage.image || yImage.width != yWidth ||
                             yImage.height != yHeight || !uImage.image ||
                             uImage.width != chromaWidth ||
                             uImage.height != chromaHeight ||
                             uImage.format != uFormat;
        if (changed) {
            waitOffscreen();
            auto newY = createImage(yWidth, yHeight, vk::Format::eR8Unorm,
                                    vk::ImageUsageFlagBits::eTransferDst |
                                        vk::ImageUsageFlagBits::eSampled);
            auto newU = createImage(chromaWidth, chromaHeight, uFormat,
                                    vk::ImageUsageFlagBits::eTransferDst |
                                        vk::ImageUsageFlagBits::eSampled);
            if (!newY || !newU) {
                if (newY) {
                    destroyImage(*newY);
                }
                if (newU) {
                    destroyImage(*newU);
                }
                return std::unexpected(newY ? newU.error() : newY.error());
            }
            ImageResource newV;
            if (!nv12) {
                auto createdV =
                    createImage(chromaWidth, chromaHeight, vk::Format::eR8Unorm,
                                vk::ImageUsageFlagBits::eTransferDst |
                                    vk::ImageUsageFlagBits::eSampled);
                if (!createdV) {
                    destroyImage(*newY);
                    destroyImage(*newU);
                    return std::unexpected(createdV.error());
                }
                newV = *createdV;
            }
            destroyImage(yImage);
            destroyImage(uImage);
            destroyImage(vImage);
            yImage = *newY;
            uImage = *newU;
            vImage = newV;
            uploadedOnce = false;
            const vk::ImageView vView = nv12 ? yImage.view : vImage.view;
            const vk::DescriptorImageInfo yInfo(
                sampler, yImage.view, vk::ImageLayout::eShaderReadOnlyOptimal);
            const vk::DescriptorImageInfo uInfo(
                sampler, uImage.view, vk::ImageLayout::eShaderReadOnlyOptimal);
            const vk::DescriptorImageInfo vInfo(
                sampler, vView, vk::ImageLayout::eShaderReadOnlyOptimal);
            const std::array<vk::WriteDescriptorSet, 3> writes = {
                vk::WriteDescriptorSet(
                    descriptorSet, 0, 0, 1,
                    vk::DescriptorType::eCombinedImageSampler, &yInfo, nullptr,
                    nullptr),
                vk::WriteDescriptorSet(
                    descriptorSet, 1, 0, 1,
                    vk::DescriptorType::eCombinedImageSampler, &uInfo, nullptr,
                    nullptr),
                vk::WriteDescriptorSet(
                    descriptorSet, 2, 0, 1,
                    vk::DescriptorType::eCombinedImageSampler, &vInfo, nullptr,
                    nullptr),
            };
            device.updateDescriptorSets(writes.size(), writes.data(), 0,
                                        nullptr);
        }
        return {};
    }

    std::expected<void, std::string> ensureStaging(vk::DeviceSize size)
    {
        if (staging.buffer && staging.size >= size) {
            return {};
        }
        waitOffscreen();
        destroyStaging();
        try {
            const vk::BufferCreateInfo bufferInfo(
                {}, size, vk::BufferUsageFlagBits::eTransferSrc,
                vk::SharingMode::eExclusive);
            staging.buffer = device.createBuffer(bufferInfo);
            const auto requirements =
                device.getBufferMemoryRequirements(staging.buffer);
            const std::uint32_t memoryIndex =
                findMemoryType(physical, requirements.memoryTypeBits,
                               vk::MemoryPropertyFlagBits::eHostVisible,
                               vk::MemoryPropertyFlagBits::eHostCoherent);
            if (memoryIndex == ~0u) {
                destroyStaging();
                return std::unexpected("no host visible Vulkan memory type");
            }
            staging.coherent = (physical.getMemoryProperties()
                                    .memoryTypes[memoryIndex]
                                    .propertyFlags &
                                vk::MemoryPropertyFlagBits::eHostCoherent) !=
                               vk::MemoryPropertyFlags{};
            staging.memory = device.allocateMemory(
                vk::MemoryAllocateInfo(requirements.size, memoryIndex));
            device.bindBufferMemory(staging.buffer, staging.memory, 0);
            staging.mapped =
                device.mapMemory(staging.memory, 0, size, vk::MemoryMapFlags{});
            staging.size = size;
            return {};
        }
        catch (const std::exception &error) {
            destroyStaging();
            return std::unexpected(error.what());
        }
    }
};

VideoPreviewRenderer::VideoPreviewRenderer(Rid viewport)
{
    prepareVulkanPreview();
    m_impl = std::make_unique<Impl>();
    m_impl->viewport = viewport;
    Impl &impl = *m_impl;
    try {
        void *rawInstance = Rvulkan_get_instance();
        void *rawPhysical = Rvulkan_get_physical_device();
        void *rawDevice = Rvulkan_get_device();
        void *rawQueue = Rvulkan_get_graphics_queue();
        if (!rawInstance || !rawPhysical || !rawDevice || !rawQueue) {
            return;
        }
        static vk::DynamicLoader loader;
        VULKAN_HPP_DEFAULT_DISPATCHER.init(loader);
        impl.instance = vk::Instance(reinterpret_cast<VkInstance>(rawInstance));
        VULKAN_HPP_DEFAULT_DISPATCHER.init(impl.instance);
        impl.physical =
            vk::PhysicalDevice(reinterpret_cast<VkPhysicalDevice>(rawPhysical));
        impl.device = vk::Device(reinterpret_cast<VkDevice>(rawDevice));
        VULKAN_HPP_DEFAULT_DISPATCHER.init(impl.device);
        impl.queue = vk::Queue(reinterpret_cast<VkQueue>(rawQueue));
        impl.queueFamily = Rvulkan_get_graphics_queue_family();

        const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {
            vk::DescriptorSetLayoutBinding(
                0, vk::DescriptorType::eCombinedImageSampler, 1,
                vk::ShaderStageFlagBits::eFragment),
            vk::DescriptorSetLayoutBinding(
                1, vk::DescriptorType::eCombinedImageSampler, 1,
                vk::ShaderStageFlagBits::eFragment),
            vk::DescriptorSetLayoutBinding(
                2, vk::DescriptorType::eCombinedImageSampler, 1,
                vk::ShaderStageFlagBits::eFragment),
        };
        impl.descriptorSetLayout = impl.device.createDescriptorSetLayout(
            vk::DescriptorSetLayoutCreateInfo({}, bindings.size(),
                                              bindings.data()));
        const vk::PushConstantRange pushRange(
            vk::ShaderStageFlagBits::eFragment, 0, sizeof(PushConstants));
        impl.pipelineLayout =
            impl.device.createPipelineLayout(vk::PipelineLayoutCreateInfo(
                {}, 1, &impl.descriptorSetLayout, 1, &pushRange));
        impl.sampler = impl.device.createSampler(vk::SamplerCreateInfo(
            vk::SamplerCreateFlags{}, vk::Filter::eLinear, vk::Filter::eLinear,
            vk::SamplerMipmapMode::eNearest,
            vk::SamplerAddressMode::eClampToEdge,
            vk::SamplerAddressMode::eClampToEdge,
            vk::SamplerAddressMode::eClampToEdge, 0.0f, VK_FALSE, 1.0f,
            VK_FALSE, vk::CompareOp::eAlways, 0.0f, 0.0f,
            vk::BorderColor::eFloatOpaqueBlack, VK_FALSE));

        const std::array<vk::DescriptorPoolSize, 1> poolSizes = {
            vk::DescriptorPoolSize(vk::DescriptorType::eCombinedImageSampler,
                                   3)};
        impl.descriptorPool =
            impl.device.createDescriptorPool(vk::DescriptorPoolCreateInfo(
                {}, 1, poolSizes.size(), poolSizes.data()));
        impl.descriptorSet =
            impl.device
                .allocateDescriptorSets(vk::DescriptorSetAllocateInfo(
                    impl.descriptorPool, 1, &impl.descriptorSetLayout))
                .at(0);

        const vk::AttachmentDescription attachment(
            {}, static_cast<vk::Format>(kOffscreenFormat),
            vk::SampleCountFlagBits::e1, vk::AttachmentLoadOp::eClear,
            vk::AttachmentStoreOp::eStore, vk::AttachmentLoadOp::eDontCare,
            vk::AttachmentStoreOp::eDontCare, vk::ImageLayout::eUndefined,
            vk::ImageLayout::eShaderReadOnlyOptimal);
        const vk::AttachmentReference reference(
            0, vk::ImageLayout::eColorAttachmentOptimal);
        const vk::SubpassDescription subpass(
            {}, vk::PipelineBindPoint::eGraphics, 0, nullptr, 1, &reference,
            nullptr, nullptr, 0, nullptr);
        const std::array<vk::SubpassDependency, 2> dependencies = {
            vk::SubpassDependency(
                VK_SUBPASS_EXTERNAL, 0,
                vk::PipelineStageFlagBits::eFragmentShader,
                vk::PipelineStageFlagBits::eColorAttachmentOutput,
                vk::AccessFlagBits::eShaderRead,
                vk::AccessFlagBits::eColorAttachmentWrite),
            vk::SubpassDependency(
                0, VK_SUBPASS_EXTERNAL,
                vk::PipelineStageFlagBits::eColorAttachmentOutput,
                vk::PipelineStageFlagBits::eFragmentShader,
                vk::AccessFlagBits::eColorAttachmentWrite,
                vk::AccessFlagBits::eShaderRead),
        };
        impl.renderPass = impl.device.createRenderPass(
            vk::RenderPassCreateInfo({}, 1, &attachment, 1, &subpass,
                                     dependencies.size(), dependencies.data()));

        const vk::ShaderModule vertModule =
            impl.device.createShaderModule(vk::ShaderModuleCreateInfo(
                {}, sizeof(kVideoVertSpv), kVideoVertSpv));
        const vk::ShaderModule fragModule =
            impl.device.createShaderModule(vk::ShaderModuleCreateInfo(
                {}, sizeof(kVideoFragSpv), kVideoFragSpv));
        const std::array<vk::PipelineShaderStageCreateInfo, 2> stages = {
            vk::PipelineShaderStageCreateInfo(
                {}, vk::ShaderStageFlagBits::eVertex, vertModule, "main"),
            vk::PipelineShaderStageCreateInfo(
                {}, vk::ShaderStageFlagBits::eFragment, fragModule, "main"),
        };
        const vk::PipelineVertexInputStateCreateInfo vertexInput;
        const vk::PipelineInputAssemblyStateCreateInfo assembly(
            {}, vk::PrimitiveTopology::eTriangleList, VK_FALSE);
        const vk::PipelineViewportStateCreateInfo viewportState({}, 1, nullptr,
                                                                1, nullptr);
        const vk::PipelineRasterizationStateCreateInfo raster(
            {}, VK_FALSE, VK_FALSE, vk::PolygonMode::eFill,
            vk::CullModeFlagBits::eNone, vk::FrontFace::eCounterClockwise,
            VK_FALSE, 0.0f, 0.0f, 0.0f, 1.0f);
        const vk::PipelineMultisampleStateCreateInfo multisample(
            {}, vk::SampleCountFlagBits::e1);
        const vk::PipelineColorBlendAttachmentState blendAttachment(
            VK_FALSE, vk::BlendFactor::eZero, vk::BlendFactor::eZero,
            vk::BlendOp::eAdd, vk::BlendFactor::eZero, vk::BlendFactor::eZero,
            vk::BlendOp::eAdd,
            vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                vk::ColorComponentFlagBits::eB |
                vk::ColorComponentFlagBits::eA);
        const vk::PipelineColorBlendStateCreateInfo blend(
            {}, VK_FALSE, vk::LogicOp::eCopy, 1, &blendAttachment);
        const std::array<vk::DynamicState, 2> dynamicStates = {
            vk::DynamicState::eViewport, vk::DynamicState::eScissor};
        const vk::PipelineDynamicStateCreateInfo dynamic(
            {}, dynamicStates.size(), dynamicStates.data());
        const vk::GraphicsPipelineCreateInfo pipelineInfo(
            {}, stages.size(), stages.data(), &vertexInput, &assembly, nullptr,
            &viewportState, &raster, &multisample, nullptr, &blend, &dynamic,
            impl.pipelineLayout, impl.renderPass, 0, VK_NULL_HANDLE, -1);
        auto result =
            impl.device.createGraphicsPipeline(VK_NULL_HANDLE, pipelineInfo);
        if (result.result != vk::Result::eSuccess) {
            return;
        }
        impl.pipeline = result.value;
        impl.device.destroyShaderModule(vertModule);
        impl.device.destroyShaderModule(fragModule);

        impl.commandPool =
            impl.device.createCommandPool(vk::CommandPoolCreateInfo(
                vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
                impl.queueFamily));
        impl.commandBuffer =
            impl.device
                .allocateCommandBuffers(vk::CommandBufferAllocateInfo(
                    impl.commandPool, vk::CommandBufferLevel::ePrimary, 1))
                .at(0);
        impl.fence = impl.device.createFence(
            vk::FenceCreateInfo(vk::FenceCreateFlagBits::eSignaled));
        impl.initialized = true;
    }
    catch (...) {
        impl.destroy();
    }
}

VideoPreviewRenderer::~VideoPreviewRenderer() = default;

std::unique_ptr<VideoPreviewRenderer> VideoPreviewRenderer::create(Rid viewport)
{
    auto renderer = std::unique_ptr<VideoPreviewRenderer>(
        new VideoPreviewRenderer(viewport));
    if (!renderer->available()) {
        return nullptr;
    }
    return renderer;
}

bool VideoPreviewRenderer::available() const
{
    return m_impl && m_impl->initialized && !m_impl->failed;
}

void VideoPreviewRenderer::clear()
{
    if (m_impl) {
        m_impl->clear();
    }
}

bool VideoPreviewRenderer::render(const core::VideoPreviewFrame &frame)
{
    if (!available() || !frame.hasYuv()) {
        return false;
    }
    Impl &impl = *m_impl;
    try {
        impl.waitOffscreen();
        int pixelWidth = 0;
        int pixelHeight = 0;
        Rviewport_get_pixel_size(impl.viewport, &pixelWidth, &pixelHeight);
        if (pixelWidth <= 0 || pixelHeight <= 0) {
            return false;
        }
        auto target = impl.ensureTarget(pixelWidth, pixelHeight);
        if (!target) {
            impl.failed = true;
            return false;
        }
        auto textures = impl.ensureTextures(frame);
        if (!textures) {
            impl.failed = true;
            return false;
        }

        const bool nv12 = frame.format == core::PreviewPixelFormat::Nv12;
        const std::uint32_t yWidth = static_cast<std::uint32_t>(frame.width);
        const std::uint32_t yHeight = static_cast<std::uint32_t>(frame.height);
        const std::uint32_t chromaWidth = nv12 ? yWidth / 2 : (yWidth + 1) / 2;
        const std::uint32_t chromaHeight =
            nv12 ? yHeight / 2 : (yHeight + 1) / 2;
        const std::size_t yBytes = static_cast<std::size_t>(yWidth) * yHeight;
        const std::size_t chromaBytes =
            nv12 ? static_cast<std::size_t>(yWidth) * chromaHeight
                 : static_cast<std::size_t>(chromaWidth) * chromaHeight;
        const std::size_t vBytes = nv12 ? 0 : chromaBytes;
        if (frame.y.size() < yBytes || frame.u.size() < chromaBytes ||
            (!nv12 && frame.v.size() < vBytes))
        {
            return false;
        }
        auto align16 = [](std::size_t value) {
            return (value + 15u) & ~std::size_t{15u};
        };
        const std::size_t uOffset = align16(yBytes);
        const std::size_t vOffset = align16(uOffset + chromaBytes);
        const vk::DeviceSize totalSize = vOffset + vBytes;
        auto staging = impl.ensureStaging(totalSize);
        if (!staging) {
            impl.failed = true;
            return false;
        }
        auto *base = static_cast<std::uint8_t *>(impl.staging.mapped);
        if (!base) {
            return false;
        }
        const int yStride = frame.yStride > 0 ? frame.yStride : frame.width;
        for (std::uint32_t row = 0; row < yHeight; ++row) {
            std::memcpy(base + static_cast<std::size_t>(row) * yWidth,
                        frame.y.data() +
                            static_cast<std::size_t>(row) * yStride,
                        yWidth);
        }
        if (nv12) {
            const int uStride = frame.uStride > 0 ? frame.uStride : frame.width;
            for (std::uint32_t row = 0; row < chromaHeight; ++row) {
                std::memcpy(
                    base + uOffset + static_cast<std::size_t>(row) * yWidth,
                    frame.u.data() + static_cast<std::size_t>(row) * uStride,
                    yWidth);
            }
        }
        else {
            const int uStride = frame.uStride > 0
                                    ? frame.uStride
                                    : static_cast<int>(chromaWidth);
            const int vStride = frame.vStride > 0
                                    ? frame.vStride
                                    : static_cast<int>(chromaWidth);
            for (std::uint32_t row = 0; row < chromaHeight; ++row) {
                std::memcpy(base + uOffset +
                                static_cast<std::size_t>(row) * chromaWidth,
                            frame.u.data() +
                                static_cast<std::size_t>(row) * uStride,
                            chromaWidth);
                std::memcpy(base + vOffset +
                                static_cast<std::size_t>(row) * chromaWidth,
                            frame.v.data() +
                                static_cast<std::size_t>(row) * vStride,
                            chromaWidth);
            }
        }
        if (!impl.staging.coherent) {
            vk::MappedMemoryRange range(impl.staging.memory, 0, VK_WHOLE_SIZE);
            (void)impl.device.flushMappedMemoryRanges(1, &range);
        }

        impl.commandBuffer.reset();
        impl.commandBuffer.begin(vk::CommandBufferBeginInfo{
            vk::CommandBufferUsageFlagBits::eOneTimeSubmit});

        const auto transition = [&](vk::Image image, vk::ImageLayout oldLayout,
                                    vk::ImageLayout newLayout,
                                    vk::PipelineStageFlags srcStage,
                                    vk::PipelineStageFlags dstStage,
                                    vk::AccessFlags srcAccess,
                                    vk::AccessFlags dstAccess) {
            const vk::ImageMemoryBarrier barrier(
                srcAccess, dstAccess, oldLayout, newLayout,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image,
                vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1,
                                          0, 1});
            impl.commandBuffer.pipelineBarrier(
                srcStage, dstStage, {}, 0, nullptr, 0, nullptr, 1, &barrier);
        };
        const vk::ImageLayout oldYLayout =
            impl.uploadedOnce ? vk::ImageLayout::eShaderReadOnlyOptimal
                              : vk::ImageLayout::eUndefined;
        const auto copyPlane = [&](ImageResource &image, std::size_t offset,
                                   std::uint32_t width, std::uint32_t height,
                                   vk::ImageLayout oldLayout) {
            transition(image.image, oldLayout,
                       vk::ImageLayout::eTransferDstOptimal,
                       vk::PipelineStageFlagBits::eFragmentShader,
                       vk::PipelineStageFlagBits::eTransfer,
                       vk::AccessFlagBits::eShaderRead,
                       vk::AccessFlagBits::eTransferWrite);
            const vk::BufferImageCopy region(
                static_cast<vk::DeviceSize>(offset), 0, 0,
                vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0,
                                           0, 1},
                vk::Offset3D{0, 0, 0}, vk::Extent3D{width, height, 1});
            impl.commandBuffer.copyBufferToImage(
                impl.staging.buffer, image.image,
                vk::ImageLayout::eTransferDstOptimal, 1, &region);
            transition(image.image, vk::ImageLayout::eTransferDstOptimal,
                       vk::ImageLayout::eShaderReadOnlyOptimal,
                       vk::PipelineStageFlagBits::eTransfer,
                       vk::PipelineStageFlagBits::eFragmentShader,
                       vk::AccessFlagBits::eTransferWrite,
                       vk::AccessFlagBits::eShaderRead);
        };
        copyPlane(impl.yImage, 0, yWidth, yHeight, oldYLayout);
        copyPlane(impl.uImage, uOffset, chromaWidth, chromaHeight, oldYLayout);
        if (!nv12) {
            copyPlane(impl.vImage, vOffset, chromaWidth, chromaHeight,
                      oldYLayout);
        }
        impl.uploadedOnce = true;

        const vk::ClearValue clearValue(
            vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}});
        const vk::RenderPassBeginInfo passInfo(
            impl.renderPass, impl.framebuffer,
            vk::Rect2D{
                vk::Offset2D{0, 0},
                vk::Extent2D{static_cast<std::uint32_t>(impl.targetWidth),
                             static_cast<std::uint32_t>(impl.targetHeight)}},
            1, &clearValue);
        impl.commandBuffer.beginRenderPass(passInfo,
                                           vk::SubpassContents::eInline);
        impl.commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics,
                                        impl.pipeline);
        impl.commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                                              impl.pipelineLayout, 0, 1,
                                              &impl.descriptorSet, 0, nullptr);
        const vk::Viewport viewport(
            0.0f, 0.0f, static_cast<float>(impl.targetWidth),
            static_cast<float>(impl.targetHeight), 0.0f, 1.0f);
        const vk::Rect2D scissor(
            vk::Offset2D{0, 0},
            vk::Extent2D{static_cast<std::uint32_t>(impl.targetWidth),
                         static_cast<std::uint32_t>(impl.targetHeight)});
        impl.commandBuffer.setViewport(0, 1, &viewport);
        impl.commandBuffer.setScissor(0, 1, &scissor);
        PushConstants push{};
        const int rotationQuarter = ((frame.rotation % 360) + 360) % 360 / 90;
        push.meta[0] = static_cast<float>(rotationQuarter);
        push.meta[1] = nv12 ? 1.0f : 0.0f;
        push.meta[2] = frame.fullRange ? 1.0f : 0.0f;
        push.meta[3] =
            frame.colorSpace == core::PreviewColorSpace::Bt601
                ? 0.0f
                : (frame.colorSpace == core::PreviewColorSpace::Bt2020 ? 2.0f
                                                                       : 1.0f);
        const bool swap = rotationQuarter == 1 || rotationQuarter == 3;
        const double displayWidth = swap ? frame.height : frame.width;
        const double displayHeight = swap ? frame.width : frame.height;
        const double scale =
            std::min(static_cast<double>(impl.targetWidth) / displayWidth,
                     static_cast<double>(impl.targetHeight) / displayHeight);
        const double destWidth =
            displayWidth * scale / static_cast<double>(impl.targetWidth);
        const double destHeight =
            displayHeight * scale / static_cast<double>(impl.targetHeight);
        push.fit[0] = static_cast<float>((1.0 - destWidth) * 0.5);
        push.fit[1] = static_cast<float>((1.0 - destHeight) * 0.5);
        push.fit[2] = static_cast<float>(destWidth);
        push.fit[3] = static_cast<float>(destHeight);
        impl.commandBuffer.pushConstants(impl.pipelineLayout,
                                         vk::ShaderStageFlagBits::eFragment, 0,
                                         sizeof(push), &push);
        impl.commandBuffer.draw(3, 1, 0, 0);
        impl.commandBuffer.endRenderPass();
        impl.commandBuffer.end();

        const vk::SubmitInfo submitInfo({}, {}, {}, 1, &impl.commandBuffer);
        {
            std::lock_guard lock(g_vulkanQueueMutex);
            (void)impl.queue.submit(1, &submitInfo, impl.fence);
        }
        impl.submitted = true;
        Rwidget_invalidate(impl.viewport);
        return true;
    }
    catch (...) {
        impl.failed = true;
        return false;
    }
}
} // namespace zenny::gui
