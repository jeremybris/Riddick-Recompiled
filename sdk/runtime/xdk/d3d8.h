#pragma once
#include <mutex>

#include "gpu/state.h"

namespace d3d {

gpu::State& State();
std::recursive_mutex& Lock();
void PresentSurface(uint32_t header);  // local change (Riddick port): shows a surface of the title's own

}  // namespace d3d
