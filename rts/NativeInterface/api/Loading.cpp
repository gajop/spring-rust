/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Loading.h"

#include "Game/LoadingState.h"
#include "Game/GlobalUnsynced.h"
#include "Net/Protocol/NetProtocol.h"
#include "Rendering/BootScreen.h"
#include "Sim/Misc/GlobalConstants.h"

static const Error INVALID_ARGUMENT_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "A load stage needs a name",
};

static const Error INVALID_PLAYER_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "No such player number",
};

static const Error INVALID_VOTE_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Not a vote on the start of the match",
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

static void NativeGetLoadPlayer(const GetLoadPlayerQuery* query, GetLoadPlayerResult* result)
{
	*result = {};
	result->step = "";
	if (query->playerID < 0 || query->playerID >= MAX_PLAYERS) {
		result->error = &INVALID_PLAYER_ERROR;
		return;
	}
	thread_local PlayerLoadStatus status;
	result->known = loading::GetPlayer(static_cast<std::uint8_t>(query->playerID), status);
	if (!result->known)
		return;
	result->connection = status.connection;
	result->connections = status.connections;
	result->phase = status.report.phase;
	result->done = status.report.done;
	result->total = status.report.total;
	result->heardMs = status.heardMs;
	result->aliveMs = status.aliveMs;
	result->changedMs = status.changedMs;
	result->vote = status.vote;
	result->step = status.report.step.c_str();
}

static void NativeGetStartWait(const GetStartWaitQuery* /*query*/, GetStartWaitResult* result)
{
	*result = {};
	StartWait wait;
	result->known = loading::GetStartWait(wait);
	if (!result->known)
		return;
	result->players = wait.players;
	result->ready = wait.ready;
	result->votesStart = wait.votesStart;
	result->votesCancel = wait.votesCancel;
	result->needed = wait.needed;
	result->canStart = wait.canStart;
	result->leftMs = (wait.leftMs == StartWait::NO_LIMIT) ? -1 : static_cast<int64_t>(wait.leftMs);
}

static void NativeVoteStart(const VoteStartQuery* query, VoteStartResult* result)
{
	if (query->vote > START_WAIT_VOTE_CANCEL) {
		result->error = &INVALID_VOTE_ERROR;
		return;
	}
	result->error = nullptr;
	if (loading::GetPhase() == loading::Phase::Waiting)
		clientNet->Send(CBaseNetProtocol::Get().SendStartVote(gu->myPlayerNum, static_cast<StartVote>(query->vote)));
}

static void NativeShowWorld(const ShowWorldQuery* /*query*/, ShowWorldResult* result)
{
	result->error = nullptr;
	if (loading::GetPhase() == loading::Phase::Waiting)
		loading::RequestShowWorld();
}

const LoadingApi LOADING_API = {
	.GetLoadState = NativeGetLoadState,
	.SetLoadStage = NativeSetLoadStage,
	.GetLoadStage = NativeGetLoadStage,
	.RequestWorldDraw = NativeRequestWorldDraw,
	.DrawBootScreen = NativeDrawBootScreen,
	.GetLoadPlayer = NativeGetLoadPlayer,
	.GetStartWait = NativeGetStartWait,
	.VoteStart = NativeVoteStart,
	.ShowWorld = NativeShowWorld,
};
