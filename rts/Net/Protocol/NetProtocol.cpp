/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// included first due to "WinSock.h has already been included" error on Windows
#include "System/SimRenderState.h"

#include "System/Net/UDPConnection.h"
#include "System/Net/LocalConnection.h"

#include "NetProtocol.h"
#include "Net/SyncSettings.h"
#include "Game/ClientSetup.h"
#include "Game/GameSetup.h"
#include "Game/LoadingState.h"
#include "Game/GlobalUnsynced.h"
#include "Sim/Misc/GlobalConstants.h"
#include "System/LoadSave/DemoRecorder.h"
// #include "System/Net/LocalConnection.h"
// #include "System/Net/UDPConnection.h"
#include "System/Net/UnpackPacket.h"
#include "System/Platform/Threading.h"
#include "System/Config/ConfigHandler.h"
#include "System/GlobalConfig.h"
#include "System/Log/ILog.h"
#include "System/SafeUtil.h"
#include "System/SimRenderBridge.h"

CONFIG(int, SourcePort).defaultValue(0);


CNetProtocol* clientNet = nullptr;

CNetProtocol::CNetProtocol() {
	static_assert(sizeof(serverConnMem) >= sizeof(netcode::UDPConnection), "");
	static_assert(sizeof(serverConnMem) >= sizeof(netcode::CLocalConnection), "");
	static_assert(sizeof(demoRecordMem) >= sizeof(CDemoRecorder), "");

	memset(serverConnMem, 0, sizeof(serverConnMem));
	memset(demoRecordMem, 0, sizeof(demoRecordMem));

	demoRecordPtr = new (demoRecordMem) CDemoRecorder();
}

CNetProtocol::~CNetProtocol()
{
	// when the client-server connection is deleted, make sure
	// the server cleans up its corresponding connection to the
	// client
	Send(CBaseNetProtocol::Get().SendQuit(__func__));
	Close(true);

	LOG("[NetProto::%s] %s",__func__, serverConnPtr->Statistics().c_str());

	spring::SafeDestruct(serverConnPtr);
	spring::SafeDestruct(demoRecordPtr);
}


inline std::unique_lock<spring::spinlock> CNetProtocol::LockOverlappingServerConnection() const
{
	if (SimRenderBridge::IsRunning())
		return std::unique_lock(serverConnMutex);
	return {};
}

void CNetProtocol::InitClient(std::shared_ptr<ClientSetup> clientSetup, const std::string& clientVersion, const std::string& clientPlatform)
{
	userName = clientSetup->myPlayerName;
	userPasswd = clientSetup->myPasswd;

	serverConnPtr = new (serverConnMem) netcode::UDPConnection(configHandler->GetInt("SourcePort"), clientSetup->hostIP, clientSetup->hostPort);
	serverConnPtr->Unmute();
	serverConnPtr->SendData(CBaseNetProtocol::Get().SendAttemptConnect(userName, userPasswd, clientVersion, clientPlatform, PackSyncSettings(LocalSyncSettings()), globalConfig.networkLossFactor));
	serverConnPtr->Flush(true);

	LOG("[NetProto::%s] connecting to IP %s on port %i using name %s", __func__, clientSetup->hostIP.c_str(), clientSetup->hostPort, userName.c_str());
}

void CNetProtocol::InitLocalClient()
{
	const auto lock = LockOverlappingServerConnection();
	serverConnPtr = new (serverConnMem) netcode::CLocalConnection();
	serverConnPtr->Flush();

	LOG("[NetProto::%s] connecting to local server", __func__);
}


void CNetProtocol::AttemptReconnect(const std::string& myVersion, const std::string& myPlatform)
{
	const auto lock = LockOverlappingServerConnection();
	netcode::UDPConnection conn(*serverConnPtr);

	conn.Unmute();
	conn.SendData(CBaseNetProtocol::Get().SendAttemptConnect(userName, userPasswd, myVersion, myPlatform, PackSyncSettings(LocalSyncSettings()), globalConfig.networkLossFactor, true));
	conn.Flush(true);

	LOG("[NetProto::%s] reconnecting to server... %ds", __func__, dynamic_cast<decltype(conn)*>(serverConnPtr)->GetReconnectSecs());
}


bool CNetProtocol::NeedsReconnect() {
	const auto lock = LockOverlappingServerConnection();
	return serverConnPtr->NeedsReconnect();
}

bool CNetProtocol::CheckTimeout(int nsecs, bool initial) const {
	const auto lock = LockOverlappingServerConnection();
	return serverConnPtr->CheckTimeout(nsecs, initial);
}

bool CNetProtocol::Connected() const
{
	const auto lock = LockOverlappingServerConnection();
	return (serverConnPtr->GetDataReceived() > 0);
}

std::string CNetProtocol::ConnectionStr() const
{
	const auto lock = LockOverlappingServerConnection();
	return serverConnPtr->GetFullAddress();
}

std::shared_ptr<const netcode::RawPacket> CNetProtocol::Peek(unsigned ahead) const
{
	const auto lock = LockOverlappingServerConnection();
	return serverConnPtr->Peek(ahead);
}

void CNetProtocol::DeleteBufferPacketAt(unsigned index)
{
	const auto lock = LockOverlappingServerConnection();
	return serverConnPtr->DeleteBufferPacketAt(index);
}


float CNetProtocol::GetPacketTime(int frameNum) const
{
	// startTime is not yet defined pre-simframe
	if (frameNum < 0)
		return SimRenderBridge::IsSimThread() ? SimRenderBridge::PublishedGameTime() : gu->gameTime;

	return (gu->startTime + frameNum * INV_GAME_SPEED);
}


std::shared_ptr<const netcode::RawPacket> CNetProtocol::GetData(int frameNum)
{
	std::lock_guard<spring::spinlock> lock(serverConnMutex);
	std::shared_ptr<const netcode::RawPacket> ret = serverConnPtr->GetData();

	if (ret == nullptr)
		return ret;
	if (ret->data[0] == NETMSG_GAMEDATA)
		return ret;

	// about this load alone, not the match
	if (demoRecordPtr->IsValid() && ret->data[0] != NETMSG_LOAD_STATUS && ret->data[0] != NETMSG_START_WAIT)
		demoRecordPtr->SaveToDemo(ret->data, ret->length, GetPacketTime(frameNum));

	return ret;
}


void CNetProtocol::Send(const netcode::RawPacket* pkt) { Send(std::shared_ptr<const netcode::RawPacket>(pkt)); }
void CNetProtocol::Send(std::shared_ptr<const netcode::RawPacket> pkt)
{
	if (SimRenderBridge::IsRunning() && Threading::IsMainThread()) {
		{
			std::lock_guard lock(clientSendMutex);
			pendingClientSends.push_back(std::move(pkt));
		}
		SimRenderBridge::NotifySimWorker();
		return;
	}

	std::lock_guard<spring::spinlock> lock(serverConnMutex);
	serverConnPtr->SendData(pkt);
}

void CNetProtocol::FlushClientSends()
{
	{
		std::lock_guard lock(clientSendMutex);
		pendingClientSends.swap(drainedClientSends);
	}

	if (drainedClientSends.empty())
		return;

	{
		std::lock_guard lock(serverConnMutex);
		for (const auto& packet : drainedClientSends)
			serverConnPtr->SendData(packet);
	}
	drainedClientSends.clear();
}


__FORCE_ALIGN_STACK__
void CNetProtocol::UpdateLoop()
{
	Threading::SetThreadName("heartbeat");

	while (keepUpdating) {
		ReportLoading();
		Update();
		spring_msecs(100).sleep();
	}
}

void CNetProtocol::ReportLoading()
{
	const spring_time now = spring_gettime();
	if (now - lastLoadReport < spring_msecs(500) || loading::GetPhase() == loading::Phase::Started)
		return;
	// only other players wait for this one; a demo's start is in the demo
	if (gameSetup == nullptr || gameSetup->hostDemo || gameSetup->GetPlayerStartingDataCont().size() < 2)
		return;
	lastLoadReport = now;

	LoadReport report;
	const uint32_t beat = loading::GetReport(report);
	Send(CBaseNetProtocol::Get().SendLoadReport(gu->myPlayerNum, report, beat));
}

void CNetProtocol::Update()
{
	// any call to clientNet->Send is unsafe while heartbeat thread exists, i.e. during loading
	std::lock_guard<spring::spinlock> lock(serverConnMutex);

	serverConnPtr->Update();
}

void CNetProtocol::Close(bool flush)
{
	std::lock_guard<spring::spinlock> lock(serverConnMutex);

	serverConnPtr->Close(flush);
}


// NOTE: has to use swap rather than assign because of Reset
void CNetProtocol::SetDemoRecorder(CDemoRecorder&& r) { std::swap(*demoRecordPtr, r); }
void CNetProtocol::ResetDemoRecorder() { SetDemoRecorder({}); }

unsigned int CNetProtocol::GetNumWaitingServerPackets() const
{
	const auto lock = LockOverlappingServerConnection();
	return (serverConnPtr->GetPacketQueueSize());
}
unsigned int CNetProtocol::GetNumWaitingPingPackets() const
{
	const auto lock = LockOverlappingServerConnection();
	return (serverConnPtr->GetNumQueuedPings());
}

