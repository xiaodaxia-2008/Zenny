#include "core/llm_service.h"

#include <stdexcept>
#include <string>

int main()
{
    using zenny::core::PolishHistory;
    const auto require = [](bool value) {
        if (!value) {
            throw std::runtime_error("polish history regression");
        }
    };

    // Old rounds are dropped once the cap is reached.
    PolishHistory history(3);
    for (int i = 0; i < 5; ++i) {
        history.record("in" + std::to_string(i), "out" + std::to_string(i));
    }
    auto turns = history.turns();
    require(turns.size() == 3);
    require(turns.front().input == "in2");
    require(turns.back().output == "out4");

    // Shrinking the cap trims immediately; zero keeps nothing.
    history.setMaxRounds(1);
    require(history.turns().size() == 1);
    require(history.maxRounds() == 1);
    history.setMaxRounds(0);
    require(history.turns().empty());

    // Incomplete rounds are ignored.
    history.record("", "out");
    history.record("in", "");
    require(history.turns().empty());

    history.setMaxRounds(2);
    history.record("a", "b");
    history.record("c", "d");
    history.record("e", "f");
    turns = history.turns();
    require(turns.size() == 2);
    require(turns.front().input == "c" && turns.back().output == "f");

    history.clear();
    require(history.turns().empty());
}
