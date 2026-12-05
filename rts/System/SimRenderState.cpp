/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/SimRenderState.h"

namespace SimRenderBridge::detail {

constinit std::atomic<bool> running{false};
constinit thread_local bool isSimThread = false;
constinit thread_local const RenderSnapshot* renderSnapshot = nullptr;

}
