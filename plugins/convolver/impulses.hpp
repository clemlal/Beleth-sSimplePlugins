// SPDX-License-Identifier: MIT
// Impulse responses built into the plugin. The list is generated from resources/ir/index.txt at build time.
#pragma once

#include <cstddef>

namespace bsp::convolver {

struct BuiltInImpulse {
    const char* name;
    const unsigned char* data;
    size_t size;
};

extern const BuiltInImpulse kBuiltInImpulses[];
extern const size_t kBuiltInImpulseCount;

}  // namespace bsp::convolver
