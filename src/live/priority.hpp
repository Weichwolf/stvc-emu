// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace stvc {
// Only the lifetime of the dedicated producer thread is affected.
[[nodiscard]] bool request_audio_priority() noexcept;
}
