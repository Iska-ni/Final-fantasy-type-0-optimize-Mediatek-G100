#pragma once
#include <cstdint>

namespace type0 {

inline constexpr std::int32_t kOk = 0;

// UNVERIFIED: these error values were written from memory of public SDK headers. They have NOT been
// checked against hardware or a trusted reference. Check them before any game logic depends on them.
inline constexpr std::int32_t kErrUnknownUid = static_cast<std::int32_t>(0x800200CBu);
inline constexpr std::int32_t kErrWaitTimeout = static_cast<std::int32_t>(0x800201A8u);
inline constexpr std::int32_t kErrWaitDeleted = static_cast<std::int32_t>(0x800201A7u);
inline constexpr std::int32_t kErrNoFile = static_cast<std::int32_t>(0x80010002u);

} // namespace type0
