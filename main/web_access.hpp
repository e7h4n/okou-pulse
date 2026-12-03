// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace okou::web {
// IPv6 ::1 and IPv4-mapped 127.0.0.1 are both local-only peers.
inline bool ipv6_loopback(const std::uint8_t *bytes) {
    bool prefix_zero = true;
    for (int i = 0; i < 10; ++i) prefix_zero = prefix_zero && bytes[i] == 0;
    if (!prefix_zero) return false;
    const bool local_v6 = bytes[10] == 0 && bytes[11] == 0 && bytes[12] == 0 &&
                          bytes[13] == 0 && bytes[14] == 0 && bytes[15] == 1;
    const bool mapped_v4 = bytes[10] == 255 && bytes[11] == 255 && bytes[12] == 127 &&
                           bytes[13] == 0 && bytes[14] == 0 && bytes[15] == 1;
    return local_v6 || mapped_v4;
}
}
