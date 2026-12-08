#pragma once
#include "platform_services.h"
#include <memory>

namespace zenny::core
{
class MiniaudioCapture final : public AudioCapture
{
public:
    MiniaudioCapture();
    ~MiniaudioCapture() override;
    std::error_code start(int sampleRate, int channels,
                          Samples samples) override;
    void stop() override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::core
