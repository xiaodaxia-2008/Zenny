#include "../input_tracker.h"

namespace zenny::core
{
namespace
{
class NullInputTracker final : public InputTracker
{
public:
    std::expected<void, std::string> start() override
    {
        return {};
    }

    void stop() override
    {
    }

    InputSnapshot poll() override
    {
        return {};
    }

    void clear() override
    {
    }
};
} // namespace

std::unique_ptr<InputTracker> createInputTracker()
{
    return std::make_unique<NullInputTracker>();
}
} // namespace zenny::core
