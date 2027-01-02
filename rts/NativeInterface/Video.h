#pragma once

#include "api/Sound.h"

namespace NativeVideo {
	void Open(const OpenVideoQuery*, OpenVideoResult*);
	void Control(const VideoControlQuery*, VideoControlResult*);
	void Frame(const VideoFrameQuery*, VideoFrameResult*);
	void Release(void* owner);
}
