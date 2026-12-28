// SPDX-License-Identifier: MIT
#pragma once

#include "bsp/core/plugin.hpp"

namespace bsp {

// The three functions a clap_entry needs. Each plugin binary holds exactly one plugin.
bool entryInit(const PluginInfo& info);
void entryDeinit();
const void* entryGetFactory(const char* factoryId);

}  // namespace bsp
