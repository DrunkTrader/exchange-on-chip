// The one place that says what a correct replay gives. The PC test and the firmware both check it.
// It holds for a CommandGenerator(kDefaultSeed) and a newly constructed Exchange.
#pragma once

#include <cstdint>

namespace exchange {

// EventHash value after this many commands. It changes only when the engine's rules, the command
// generator or the hash change on purpose.
inline constexpr std::uint64_t kGoldenCommands = 1'000'000;
inline constexpr std::uint64_t kGoldenHash = 0xcd891903077a6b03;

}  // namespace exchange
