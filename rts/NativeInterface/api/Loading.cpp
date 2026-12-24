/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Loading.h"

#include "Game/LoadingState.h"
#include "Rendering/BootScreen.h"

static const Error INVALID_ARGUMENT_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "A load stage needs a name",
};

static void NativeGetLoadState(const GetLoadStateQuery* /*query*/, GetLoadStateResult* result)
{
	result->error = nullptr;
	result->phase = static_cast<uint32_t>(loading::GetPhase());
	loading::GetWorldStep(result->worldDone, result->worldTotal);
	result->elapsedMicros = loading::ElapsedMicros();
}

static void NativeSetLoadStage(const SetLoadStageQuery* query, SetLoadStageResult* result)
{
	if (query->name == nullptr || query->name[0] == '\0') {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	result->error = nullptr;
	loading::SetStage(query->name, query->done, query->total);
}

static void NativeGetLoadStage(const GetLoadStageQuery* query, GetLoadStageResult* result)
{
	if (query->name == nullptr || query->name[0] == '\0') {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	result->error = nullptr;
	result->done = 0;
	result->total = 0;
	result->known = loading::GetStage(query->name, result->done, result->total);
}

static void NativeRequestWorldDraw(const RequestWorldDrawQuery* /*query*/, RequestWorldDrawResult* result)
{
	result->error = nullptr;
	loading::RequestWorldDraw();
}

static void NativeDrawBootScreen(const DrawBootScreenQuery* /*query*/, DrawBootScreenResult* result)
{
	result->error = nullptr;
	result->seconds = 0.0f;
	result->drawn = BootScreen::Draw(result->seconds);
}

const LoadingApi LOADING_API = {
	.GetLoadState = NativeGetLoadState,
	.SetLoadStage = NativeSetLoadStage,
	.GetLoadStage = NativeGetLoadStage,
	.RequestWorldDraw = NativeRequestWorldDraw,
	.DrawBootScreen = NativeDrawBootScreen,
};
