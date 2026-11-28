#pragma once
// For tests that link the upscaler directly (cotw_upscaler); the mod itself never calls these.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cotw::upscaler_testing {

// While on, every FSR context created adds AMD's debug checker (FFX_UPSCALE_ENABLE_DEBUG_CHECKING), and the messages
// the SDK sends are kept for take_messages as well as logged. Off by default; the mod's own flags are then unchanged.
void set_debug_checking(bool on);

struct Message {
  std::uint32_t type;  // FFX_API_MESSAGE_TYPE_ERROR (0) or FFX_API_MESSAGE_TYPE_WARNING (1)
  std::wstring text;
};

// The messages kept since the last call, oldest first. Empties the list.
std::vector<Message> take_messages();

// While set, Upscaler::create predicts this FSR major version instead of the one AMD's version list gives, so a test
// can make the prediction wrong. Unset by default.
void force_predicted_major(std::optional<unsigned> major);

// Video memory in bytes that the SDK reported for the most recently created context. Nothing when the query failed or
// no context has been created yet.
std::optional<std::uint64_t> last_video_memory_bytes();

}  // namespace cotw::upscaler_testing
