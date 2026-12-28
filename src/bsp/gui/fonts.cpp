// SPDX-License-Identifier: MIT
#include "bsp/gui/fonts.hpp"

extern const unsigned long long beleth_font_regular[];
extern const unsigned long long beleth_font_semibold[];

namespace bsp::fonts {
const unsigned char* regular() { return reinterpret_cast<const unsigned char*>(beleth_font_regular); }
const unsigned char* semiBold() { return reinterpret_cast<const unsigned char*>(beleth_font_semibold); }
}  // namespace bsp::fonts
