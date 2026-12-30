// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "renderer.h"
#include "../memory.h"

namespace gxm { std::unique_ptr<Renderer> put_apart(Memory& m, std::unique_ptr<Renderer> r); }
