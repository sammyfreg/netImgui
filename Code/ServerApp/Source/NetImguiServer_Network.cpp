//=================================================================================================
// CONNECTION FLOW
//
// A connection can be started by either side. Each way has its own thread, running until shutdown.
// Both end with the same handshake, and each connected client then gets its own communication thread.
//
// 1) Client reaches the Server											(NetworkConnectRequest_Receive)
//	- Client calls 'NetImgui::ConnectToApp()'
//	- Server listens on 1 port (8888 by default), and keeps trying to open it when unavailable
//	- No client configuration is involved
//
// 2) Server reaches the Clients										(NetworkConnectRequest_Send)
//	- Client calls 'NetImgui::ConnectFromApp()' and listens on a port (8889 by default). When already
//	  taken (by another client for example), it uses the first one available among the next
//	  'NETIMGUI_CLIENT_PORT_RETRY' ports
//	- Server looks for them with the client configurations (host name + assigned port). The same
//	  configuration can connect to several clients, and keeps looking for more once connected
//	- Every 0.5 second (plus the time taken by the attempts):
//		- Connect requested by user:	Try the assigned port and all of the next ones
//		- Auto connect:					Alternate between the assigned port of every configurations,
//										and the next ports of every configurations. Most clients are
//										expected on the assigned port, no need to wait on the others
//	- Ports of a same pass are tried at the same time, 1 thread each (PortAttempt), because Windows
//	  needs more than 1 second to find that nobody is listening. Results are then processed one by
//	  one, and gathered per configuration (ConfigAttempt) to report its status
//	- Ports always skipped:				Already connected to, or used by this Server to listen
//	- Ports also skipped by auto connect:
//		- Next port that is the assigned port of another auto connect configuration, on the same host
//		- Port with a recent failure (PortDelay): 30 seconds when the client refused us, 5 seconds on
//		  other handshake errors, 10 seconds when the host name takes too long to resolve
//	- Auto connect also pauses a few seconds on a configuration, after the user asked to connect or
//	  disconnect 1 of its clients
//
// 3) Handshake, used by both											(Communications_InitializeClient)
//	- Server sends its 'CmdVersion', then waits up to 5 seconds for the one of the client
//	- Refused when: not a NetImgui client, incompatible version, or client already has a server
//	- Client that already has a server can be taken over, unless that server blocks it. Never done
//	  automatically: configuration status becomes 'Available', and user must press its 'Takeover'
//	  button (ConnectForce). Only the client that was reported is then taken over
//	- Client that reached the Server from another computer also needs to be accepted by the user, once
//	  per address (ClientApprovalLoop). Until then, it stays connected but nothing is exchanged with it
//	- When accepted, 'Communications_ClientExchangeLoop' exchanges commands until disconnection
//=================================================================================================
#include "Private/NetImgui_WarningDisableStd.h"
#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <Private/NetImgui_Network.h>
#include <Private/NetImgui_CmdPackets.h>
#include "NetImguiServer_App.h"
#include "NetImguiServer_Network.h"
#include "NetImguiServer_RemoteClient.h"
#include "NetImguiServer_Config.h"
#include "NetImguiServer_UI.h"

using namespace NetImgui::Internal;

namespace NetImguiServer { namespace Network
{
using atomic_SocketInfo			= std::atomic<::Network::SocketInfo*>;
static std::atomic_bool			gbShutdown(false);				// Set to true when NetImguiServer exiting
static atomic_SocketInfo		gListenSocket(nullptr);			// Need global access to kill socket on shutdown
static std::atomic_uint32_t		gActiveClientThreadCount(0);	// How many active client connection currently running
static std::atomic_bool			gActiveThreadConnectOut(false);	// True while Server is still trying to connect to new clients
static std::atomic_bool			gActiveThreadConnectIn(false);	// True while Server is still trying to receive connection from new clients
static std::atomic_uint64_t		gStatsDataSent(0);
static std::atomic_uint64_t		gStatsDataRcvd(0);

//=================================================================================================
// Clients that were reached with a client configuration.
// The same configuration can be connected to several clients, each one using a different port
//=================================================================================================
struct ConfigConnection
{
	const RemoteClient::Client*	mpClient	= nullptr;
	uint32_t					mConfigID	= NetImguiServer::Config::Client::kInvalidRuntimeID;
	uint32_t					mPort		= 0;
	std::string					mHostName;
};
static std::vector<ConfigConnection>	gConfigConnections;
static std::mutex						gConfigConnectionsLock;

// Note: 'gConfigConnectionsLock' should have already locked before calling this
static void ConfigStatusUpdate(uint32_t configID, NetImguiServer::Config::Client::eStatus status)
{
	for(const ConfigConnection& connection : gConfigConnections){
		if( connection.mConfigID == configID ){
			status = NetImguiServer::Config::Client::eStatus::Connected;
		}
	}
	NetImguiServer::Config::Client::SetProperty_Status(configID, status);
}

// Change the status of a configuration, unless it is still connected to a client
static void SetConfigStatus(uint32_t configID, NetImguiServer::Config::Client::eStatus status)
{
	std::lock_guard<std::mutex> guard(gConfigConnectionsLock);
	ConfigStatusUpdate(configID, status);
}

static void ConfigConnectionAdd(const RemoteClient::Client& client, const NetImguiServer::Config::Client& config)
{
	std::lock_guard<std::mutex> guard(gConfigConnectionsLock);
	ConfigConnection connection;
	connection.mpClient		= &client;
	connection.mConfigID	= config.mRuntimeID;
	connection.mPort		= static_cast<uint32_t>(client.mConnectPort);
	connection.mHostName	= config.mHostName;
	gConfigConnections.push_back(connection);
	ConfigStatusUpdate(config.mRuntimeID, NetImguiServer::Config::Client::eStatus::Connected);
}

static void ConfigConnectionRemove(const RemoteClient::Client& client)
{
	std::lock_guard<std::mutex> guard(gConfigConnectionsLock);
	for(size_t i(0); i < gConfigConnections.size(); ++i)
	{
		if( gConfigConnections[i].mpClient == &client )
		{
			const uint32_t configID = gConfigConnections[i].mConfigID;
			gConfigConnections.erase(gConfigConnections.begin() + static_cast<std::ptrdiff_t>(i));
			ConfigStatusUpdate(configID, NetImguiServer::Config::Client::eStatus::Disconnected);
			return;
		}
	}
}

// Connected to the client using this port, no matter which configuration was used
static bool IsPortConnected(const char* hostName, uint32_t port)
{
	std::lock_guard<std::mutex> guard(gConfigConnectionsLock);
	for(const ConfigConnection& connection : gConfigConnections){
		if( connection.mPort == port && connection.mHostName == hostName ){
			return true;
		}
	}
	return false;
}

// First number not used by another client of the same configuration
static uint32_t GetFreeConfigClientNumber(uint32_t configID)
{
	std::lock_guard<std::mutex> guard(gConfigConnectionsLock);
	for(uint32_t number(1); ; ++number)
	{
		bool bUsed(false);
		for(const ConfigConnection& connection : gConfigConnections){
			bUsed |= connection.mConfigID == configID && connection.mpClient->mConfigClientNumber == number;
		}
		if( !bUsed ){
			return number;
		}
	}
}

//=================================================================================================
// (IN) COMMAND TEXTURE
//=================================================================================================
void Communications_Incoming_CmdTexture(RemoteClient::Client& Client)
{
	auto pCmdTexture				= reinterpret_cast<NetImgui::Internal::CmdTexture*>(Client.mPendingRcv.pCommand);
	if( !pCmdTexture->ToPointersChecked() ){
		Client.mpInvalidData		= "texture";
		Client.mPendingRcv.bError	= true;
		return;
	}
	Client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data

	// For debug tracking
	uint32_t idx									= Client.mTextureHistoryIndex % IM_ARRAYSIZE(Client.mTextureHistory);
	Client.mTextureHistory[idx].UpdateId			= Client.mTextureHistoryIndex++;
	Client.mTextureHistory[idx].Frame				= Client.mLastDrawFrameIndex;
	Client.mTextureHistory[idx].ClientId			= pCmdTexture->mTextureClientID;
	Client.mTextureHistory[idx].Format				= pCmdTexture->mFormat;
	Client.mTextureHistory[idx].isCreate			= pCmdTexture->mStatus == CmdTexture::eType::Create;
	Client.mTextureHistory[idx].isDestroy			= pCmdTexture->mStatus == CmdTexture::eType::Destroy;
	Client.mTextureHistory[idx].isUpdate			= pCmdTexture->mStatus == CmdTexture::eType::Update;
	Client.mTextureHistory[idx].isDearImguiManaged	= pCmdTexture->mUpdatable != 0; // For now always true, but might change
	Client.mTextureHistory[idx].x					= pCmdTexture->mOffsetX;
	Client.mTextureHistory[idx].y					= pCmdTexture->mOffsetY;
	Client.mTextureHistory[idx].w					= pCmdTexture->mWidth;
	Client.mTextureHistory[idx].h					= pCmdTexture->mHeight;
	Client.ReceiveTexture(pCmdTexture);
}

//=================================================================================================
// (IN) COMMAND BACKGROUND
//=================================================================================================
void Communications_Incoming_CmdBackground(RemoteClient::Client& Client)
{
	auto pCmdBackground				= reinterpret_cast<NetImgui::Internal::CmdBackground*>(Client.mPendingRcv.pCommand);
	Client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	Client.mPendingBackgroundIn.Assign(pCmdBackground);
}

//=================================================================================================
// (IN) COMMAND DRAW FRAME
//=================================================================================================
void Communications_Incoming_CmdDrawFrame(RemoteClient::Client& Client)
{
	auto pCmdDraw					= reinterpret_cast<NetImgui::Internal::CmdDrawFrame*>(Client.mPendingRcv.pCommand);
	if( !pCmdDraw->ToPointersChecked() ){
		Client.mpInvalidData		= "frame";
		Client.mPendingRcv.bError	= true;
		return;
	}
	Client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	Client.ReceiveDrawFrame(pCmdDraw);
}

//=================================================================================================
// (IN) COMMAND CLIPBOARD
//=================================================================================================
void Communications_Incoming_CmdClipboard(RemoteClient::Client& Client)
{
	auto pCmdClipboard				= reinterpret_cast<NetImgui::Internal::CmdClipboard*>(Client.mPendingRcv.pCommand);
	if( !pCmdClipboard->ToPointersChecked() ){
		Client.mpInvalidData		= "clipboard";
		Client.mPendingRcv.bError	= true;
		return;
	}
	Client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	Client.mPendingClipboardIn.Assign(pCmdClipboard);
}

//=================================================================================================
// (IN) COMMAND CLIENT NAME
//=================================================================================================
void Communications_Incoming_CmdClientName(RemoteClient::Client& Client)
{
	auto pCmdClientName				= reinterpret_cast<NetImgui::Internal::CmdClientName*>(Client.mPendingRcv.pCommand);
	Client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	pCmdClientName->mClientName[ArrayCount(pCmdClientName->mClientName)-1] = 0; // Never trust the other side to terminate its strings
	Client.mPendingClientNameIn.Assign(pCmdClientName);
}

//=================================================================================================
// (IN) COMMAND SEND FILE
//=================================================================================================
void Communications_Incoming_CmdSendFile(RemoteClient::Client& Client)
{
#if SERVER_SENDFILE_ENABLED
	auto pCmdSendFile				= reinterpret_cast<NetImgui::Internal::CmdSendFile*>(Client.mPendingRcv.pCommand);
	if( !pCmdSendFile->ToPointersChecked() ){
		Client.mpInvalidData		= "file";
		Client.mPendingRcv.bError	= true;
		return;
	}
	Client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	Client.ReceiveFile(pCmdSendFile);
#else
	IM_UNUSED(Client);						// Ignored. Clients know that this Server doesn't accept files
#endif
}

//=================================================================================================
// Receive every commands sent by remote client and process them
//=================================================================================================
void Communications_Incoming(RemoteClient::Client& Client)
{
	if( ::Network::DataReceivePending(Client.mpSocket) )
	{
		NetImgui::Internal::Network::CommandReceive(Client.mpSocket, Client.mPendingRcv, Client.mCmdHeaderRcv, Client.mFileSizeMaxMB*kMegabyte);

		// Command fully received from Client, process it
		if( Client.mPendingRcv.IsDone() )
		{
			if( !Client.mPendingRcv.IsError() )
			{
				Client.mStatsDataRcvd		+= Client.mPendingRcv.pCommand->mSize;
				Client.mLastIncomingComTime	= std::chrono::steady_clock::now();
				switch( Client.mPendingRcv.pCommand->mType )
				{
					case NetImgui::Internal::CmdHeader::eCommands::Texture:		Communications_Incoming_CmdTexture(Client);		break;
					case NetImgui::Internal::CmdHeader::eCommands::Background:	Communications_Incoming_CmdBackground(Client);	break;
					case NetImgui::Internal::CmdHeader::eCommands::DrawFrame:	Communications_Incoming_CmdDrawFrame(Client);	break;
					case NetImgui::Internal::CmdHeader::eCommands::Clipboard:	Communications_Incoming_CmdClipboard(Client);	break;
					case NetImgui::Internal::CmdHeader::eCommands::ClientName:	Communications_Incoming_CmdClientName(Client);	break;
					case NetImgui::Internal::CmdHeader::eCommands::SendFile:	Communications_Incoming_CmdSendFile(Client);	break;
					// Commands not received in main loop, by Server
					case NetImgui::Internal::CmdHeader::eCommands::Version:
					case NetImgui::Internal::CmdHeader::eCommands::Input:
					case NetImgui::Internal::CmdHeader::eCommands::Count:	break;
				}
			}

			// Reset pending read
			if( Client.mPendingRcv.IsError() )
			{
				const bool bHeaderDone = Client.mPendingRcv.pCommand == &Client.mCmdHeaderRcv && Client.mPendingRcv.SizeCurrent >= sizeof(CmdHeader);
				if( bHeaderDone && !IsCmdSizeValid(Client.mCmdHeaderRcv, Client.mFileSizeMaxMB*kMegabyte) ){
					Client.mpInvalidData = "command size";
				}
				Client.mbConnectionLost		= Client.mpInvalidData == nullptr;
				Client.mbDisconnectPending	= true;
			}
			NetImgui::Internal::Network::CommandEndPendingCom(Client.mPendingRcv);
		}
	}
	// Prevent high CPU usage when waiting for new data
	else
	{
		//std::this_thread::yield();
		std::this_thread::sleep_for(std::chrono::microseconds(250));
	}
}

//=================================================================================================
// Send the updates to RemoteClient
// Ends with a Ping Command (signal a end of commands)
//=================================================================================================
void Communications_Outgoing(RemoteClient::Client& Client)
{
	//---------------------------------------------------------------------------------------------
	// Try finishing sending a pending command to Server
	//---------------------------------------------------------------------------------------------
	if( Client.mPendingSend.IsPending() )
	{
		::Network::DataSend(Client.mpSocket, Client.mPendingSend);

		// Free allocated memory for command
		if( Client.mPendingSend.IsDone() )
		{
			if( Client.mPendingSend.IsError() ){
				Client.mbConnectionLost		= true;
				Client.mbDisconnectPending	= true;
			}
			Client.mStatsDataSent += Client.mPendingSend.pCommand->mSize;
			NetImgui::Internal::Network::CommandEndPendingCom(Client.mPendingSend);
		}
	}

	if( Client.mPendingSend.IsIdle() )
	{
		// The input could be a 'paste' of the clipboard, that must then be received first. The main thread
		// adds the clipboard before the input, so taking the input first makes sure to see its clipboard
		if( !Client.mpInputNext ){
			Client.mpInputNext							= Client.TakePendingInput();
		}
		NetImgui::Internal::CmdClipboard* pClipboardCmd = Client.TakePendingClipboard();
		if( pClipboardCmd ){
			pClipboardCmd->ToOffsets();
			Client.mPendingSend.pCommand				= pClipboardCmd;
		}
		else{
			Client.mPendingSend.pCommand				= Client.mpInputNext;
			Client.mpInputNext							= nullptr;
		}
		Client.mPendingSend.bAutoFree					= true;
	}
}

//=================================================================================================
// Update communications stats of a client, after a frame
//=================================================================================================
void Communications_UpdateClientStats(RemoteClient::Client& Client)
{
	// Update data transfer stats
	auto elapsedTime = std::chrono::steady_clock::now() - Client.mStatsTime;
	if( std::chrono::duration_cast<std::chrono::milliseconds>(elapsedTime).count() >= 250 ){
		constexpr uint64_t kHysteresis	= 10; // out of 100
		uint64_t newDataRcvd			= Client.mStatsDataRcvd - Client.mStatsDataRcvdPrev;
		uint64_t newDataSent			= Client.mStatsDataSent - Client.mStatsDataSentPrev;
		uint64_t tmMicrosS				= std::chrono::duration_cast<std::chrono::microseconds>(elapsedTime).count();
		uint32_t newDataRcvdBps			= static_cast<uint32_t>(newDataRcvd * 1000000u / tmMicrosS);
		uint32_t newDataSentBps			= static_cast<uint32_t>(newDataSent * 1000000u / tmMicrosS);
		Client.mStatsRcvdBps			= (Client.mStatsRcvdBps*(100u-kHysteresis) + newDataRcvdBps*kHysteresis)/100u;
		Client.mStatsSentBps			= (Client.mStatsSentBps*(100u-kHysteresis) + newDataSentBps*kHysteresis)/100u;
		gStatsDataRcvd					+= newDataRcvd;
		gStatsDataSent					+= newDataSent;

		Client.mStatsTime				= std::chrono::steady_clock::now();
		Client.mStatsDataRcvdPrev		= Client.mStatsDataRcvd;
		Client.mStatsDataSentPrev		= Client.mStatsDataSent;
	}
}

//=================================================================================================
// Keep sending/receiving commands to Remote Client, until disconnection occurs
//=================================================================================================
// Note: Caller counts it in 'gActiveClientThreadCount' before starting it, so shutdown always waits on it
void Communications_ClientExchangeLoop(RemoteClient::Client* pClient)
{
	const std::string clientName	= pClient->mInfoName; // Main thread can rename the client later
	pClient->mbDisconnectPending	= false;
	pClient->mbIsConnected			= true;
	while ( !gbShutdown && !pClient->mbDisconnectPending )
	{
		Communications_Outgoing(*pClient);
		Communications_Incoming(*pClient);
		Communications_UpdateClientStats(*pClient);
	}
	ConfigConnectionRemove(*pClient);
	NetImgui::Internal::Network::Disconnect(pClient->mpSocket);
	NetImgui::Internal::Network::CommandEndPendingCom(pClient->mPendingRcv); // Free commands that were in the middle of a transfer
	NetImgui::Internal::Network::CommandEndPendingCom(pClient->mPendingSend);
	NetImgui::Internal::netImguiDeleteSafe(pClient->mpInputNext);
	if( pClient->mpInvalidData ){
		UI::Log(UI::eLogType::Error, "Disconnected from client '%s:%i' (%s): Received an invalid %s", pClient->mConnectHost, pClient->mConnectPort, clientName.c_str(), pClient->mpInvalidData);
	}
	else{
		UI::Log(UI::eLogType::Info, "Disconnected from client '%s:%i' (%s): %s", pClient->mConnectHost, pClient->mConnectPort, clientName.c_str(),
			pClient->mbConnectionLost	? "Connection closed by the client, or lost" :
			gbShutdown					? "Server is closing"
										: "Requested by the server user");
	}
	pClient->Release();
	gActiveClientThreadCount--;
}

//=================================================================================================
// Log a new client, before exchanging with it
//=================================================================================================
static void LogConnected(const RemoteClient::Client& client, const char* origin)
{
	UI::Log(UI::eLogType::Info, "Connected to client '%s:%i' (%s): %s, using Dear ImGui %s and NetImgui %s", client.mConnectHost, client.mConnectPort,
		client.mInfoName, origin, client.mInfoImguiVerName, client.mInfoNetImguiVerName);
#if SERVER_SENDFILE_ENABLED
	if( client.mFileSizeMaxMB == 0 ){
		UI::Log(UI::eLogType::Info, "Files of client '%s:%i' won't be accepted, it isn't on the local network", client.mConnectHost, client.mConnectPort);
	}
#endif
}

#if NETIMGUI_SERVER_APPROVAL_ENABLED
//=================================================================================================
// Answers of the user about unknown clients, per numeric address
//=================================================================================================
struct Approval
{
	enum class eState : uint8_t { Waiting, Allowed, Refused };
	ApprovalRequest	mRequest;
	eState			mState			= eState::Waiting;
	uint32_t		mWaitingCount	= 0;	// Connections waiting for the answer
};
static std::vector<Approval>	gApprovals;	// Oldest first
static std::mutex				gApprovalsLock;

// Note: 'gApprovalsLock' should have already locked before calling this
static Approval* ApprovalFind(const std::string& address)
{
	for(Approval& approval : gApprovals){
		if( approval.mRequest.mAddress == address ){
			return &approval;
		}
	}
	return nullptr;
}

bool GetApprovalRequest(ApprovalRequest& outRequest)
{
	std::lock_guard<std::mutex> guard(gApprovalsLock);
	for(const Approval& approval : gApprovals){
		if( approval.mState == Approval::eState::Waiting ){
			outRequest = approval.mRequest;
			return true;
		}
	}
	return false;
}

void SetApproval(const std::string& address, bool bAllowed)
{
	std::lock_guard<std::mutex> guard(gApprovalsLock);
	Approval* pApproval = ApprovalFind(address);
	if( pApproval )
	{
		pApproval->mState = bAllowed ? Approval::eState::Allowed : Approval::eState::Refused;
		UI::Log(UI::eLogType::Info, "Clients of address '%s' %s by the server user, until the server is closed", address.c_str(), bAllowed ? "allowed" : "refused");
	}
}

//=================================================================================================
// Add a connection to the ones waiting for an answer. Returns false when there are already too many,
// leaving room for other clients
//=================================================================================================
static bool ApprovalWaitBegin(const std::string& address, const RemoteClient::Client& client)
{
	constexpr uint32_t kWaitingMax = 4;
	std::lock_guard<std::mutex> guard(gApprovalsLock);
	uint32_t waitingCount(0);
	for(const Approval& approval : gApprovals){
		waitingCount += approval.mWaitingCount;
	}
	if( waitingCount >= kWaitingMax ){
		return false;
	}

	Approval* pApproval = ApprovalFind(address);
	if( !pApproval )
	{
		gApprovals.emplace_back();
		pApproval						= &gApprovals.back();
		pApproval->mRequest.mAddress	= address;
		pApproval->mRequest.mHostName	= client.mConnectHost;
		pApproval->mRequest.mClientName	= client.mInfoName;
	}
	pApproval->mWaitingCount++;
	return true;
}

//=================================================================================================
// Wait for the answer of the user, before starting to communicate with an unknown client.
// Note: Nothing sent by the client is looked at while waiting, not even to detect that it's gone
//=================================================================================================
void Communications_ClientApprovalLoop(RemoteClient::Client* pClient, const std::string address)
{
	const auto timeoutTime		= std::chrono::steady_clock::now() + std::chrono::minutes(2);
	Approval::eState state		= Approval::eState::Waiting;
	while( !gbShutdown && state == Approval::eState::Waiting && std::chrono::steady_clock::now() < timeoutTime )
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
		std::lock_guard<std::mutex> guard(gApprovalsLock);
		state = ApprovalFind(address)->mState;
	}

	{
		std::lock_guard<std::mutex> guard(gApprovalsLock);
		Approval* pApproval		= ApprovalFind(address);
		state					= pApproval->mState;
		pApproval->mWaitingCount--;
		if( state == Approval::eState::Waiting && pApproval->mWaitingCount == 0 ){
			gApprovals.erase(gApprovals.begin() + (pApproval - gApprovals.data())); // Ask again next time
		}
	}

	if( state == Approval::eState::Allowed && !gbShutdown )
	{
		pClient->mConnectedTime	= std::chrono::steady_clock::now();
		LogConnected(*pClient, "Allowed by the server user");
		Communications_ClientExchangeLoop(pClient); // Takes care of 'gActiveClientThreadCount'
		return;
	}
	else
	{
		if( state == Approval::eState::Waiting && !gbShutdown ){
			UI::Log(UI::eLogType::Error, "Refused client '%s:%i' (%s): No answer from the server user", pClient->mConnectHost, pClient->mConnectPort, address.c_str());
		}
		NetImgui::Internal::Network::Disconnect(pClient->mpSocket);
		pClient->mbIsFree = true; // Never displayed, no resource to release
	}
	gActiveClientThreadCount--;
}
#endif // NETIMGUI_SERVER_APPROVAL_ENABLED

//=================================================================================================
// Establish connection with Remote Client
// Makes sure that Server/Client are compatible. When they are not, 'zErrorMsg' receives the reason
//=================================================================================================
bool Communications_InitializeClient(NetImgui::Internal::Network::SocketInfo* pClientSocket, RemoteClient::Client* pClient, bool ConnectForce, bool bIsUnknown, char (&zErrorMsg)[128])
{
	NetImgui::Internal::StringCopy(zErrorMsg, "Connection lost before the client answered");
	NetImgui::Internal::CmdVersion cmdVersionSend, cmdVersionRcv;
	NetImgui::Internal::PendingCom PendingRcv, PendingSend;

	//---------------------------------------------------------------------------------------------
	// Handshake confirming connection validity
	//---------------------------------------------------------------------------------------------
	NetImgui::Internal::StringCopy(cmdVersionSend.mClientName, bIsUnknown ? "NetImgui Server" : NetImguiServer::App::HAL_GetServerName()); // Don't tell the user name to anyone
	const bool ConnectExclusive	= NetImguiServer::Config::Client::GetProperty_BlockTakeover(pClient->mClientConfigID);
	cmdVersionSend.mFlags		|= ConnectExclusive ? static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::ConnectExclusive) : 0;
	cmdVersionSend.mFlags		|= ConnectForce ? static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::ConnectForce) : 0;
#if SERVER_SENDFILE_ENABLED
	static_assert(NETIMGUI_SENDFILE_SIZE_MAX_MB > 0 && NETIMGUI_SENDFILE_SIZE_MAX_MB <= kFileSizeLimitMB, "Invalid maximum file size. To not accept files, use 'NETIMGUI_SENDFILE_ENABLED' instead");
	const bool bAcceptFiles		= !NETIMGUI_SENDFILE_LOCAL_ONLY || NetImguiServer::App::HAL_IsLocalNetwork(pClientSocket);
	pClient->mFileSizeMaxMB		= bAcceptFiles ? NETIMGUI_SENDFILE_SIZE_MAX_MB : 0;
#endif
	cmdVersionSend.mFileSizeMaxMB	= static_cast<uint16_t>(pClient->mFileSizeMaxMB);
	PendingSend.pCommand		= &cmdVersionSend;
	while( !gbShutdown && !PendingSend.IsDone() ){
		::Network::DataSend(pClientSocket, PendingSend);
	}

	if( !PendingSend.IsError() )
	{
		PendingRcv.pCommand	= &cmdVersionRcv;
		// Abort the handshake when the Client stays silent, since other connections wait on this one to be done
		const std::chrono::steady_clock::time_point handshakeTimeoutTime	= std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while( !gbShutdown && NetImgui::Internal::Network::CommandReceiveHandshakeStep(pClientSocket, PendingRcv, handshakeTimeoutTime) );
		if( PendingRcv.IsError() && std::chrono::steady_clock::now() >= handshakeTimeoutTime ){
			NetImgui::Internal::StringCopy(zErrorMsg, "No answer from the client");
		}

		// Probably another program using this port
		if( cmdVersionRcv.mType != NetImgui::Internal::CmdHeader::eCommands::Version )
		{
			NetImgui::Internal::StringCopy(zErrorMsg, "Not a NetImgui client");
			SetConfigStatus(pClient->mClientConfigID, NetImguiServer::Config::Client::eStatus::Disconnected);
			return false;
		}

		// A 'Version' command of another size comes from an incompatible NetImgui version
		if( cmdVersionRcv.mSize != sizeof(cmdVersionRcv) )
		{
			NetImgui::Internal::StringCopy(zErrorMsg, "Client uses an incompatible NetImgui version");
			SetConfigStatus(pClient->mClientConfigID, NetImguiServer::Config::Client::eStatus::ErrorVer);
			return false;
		}

		// Never validate a handshake we gave up waiting on
		if( !gbShutdown && !PendingRcv.IsError() )
		{
			//-------------------------------------------------------------------------------------
			// Connection accepted, initialize client
			//-------------------------------------------------------------------------------------
			if( cmdVersionRcv.mVersion != NetImgui::Internal::CmdVersion::eVersion::_current )
			{
				NetImgui::Internal::StringFormat(zErrorMsg, "Client uses communication version %u, but Server uses %u",
					static_cast<uint32_t>(cmdVersionRcv.mVersion), static_cast<uint32_t>(NetImgui::Internal::CmdVersion::eVersion::_current));
				SetConfigStatus(pClient->mClientConfigID, NetImguiServer::Config::Client::eStatus::ErrorVer);
				return false;
			}
			else if(cmdVersionRcv.mFlags & static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::IsConnected) )
			{
				bool bAvailable = (cmdVersionRcv.mFlags & static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::IsUnavailable)) == 0;
				NetImgui::Internal::StringCopy(zErrorMsg, bAvailable ? "Already connected to a server, but can be taken over"
																	 : "Already connected to a server, and can't be taken over");
				SetConfigStatus(pClient->mClientConfigID, bAvailable ? NetImguiServer::Config::Client::eStatus::Available
																										: NetImguiServer::Config::Client::eStatus::ErrorBusy);
				return false;
			}

			// Never trust the other side to terminate its strings
			cmdVersionRcv.mClientName[ArrayCount(cmdVersionRcv.mClientName)-1]				= 0;
			cmdVersionRcv.mImguiVerName[ArrayCount(cmdVersionRcv.mImguiVerName)-1]			= 0;
			cmdVersionRcv.mNetImguiVerName[ArrayCount(cmdVersionRcv.mNetImguiVerName)-1]	= 0;

			pClient->Initialize();
			pClient->mInfoImguiVerID	= cmdVersionRcv.mImguiVerID;
			pClient->mInfoNetImguiVerID = cmdVersionRcv.mNetImguiVerID;
			pClient->mPendingRcv		= PendingCom();
			pClient->mPendingSend		= PendingCom();
			if( (cmdVersionRcv.mRGBA32_R_Shift != IM_COL32_R_SHIFT) ||
				(cmdVersionRcv.mRGBA32_G_Shift != IM_COL32_G_SHIFT) ||
				(cmdVersionRcv.mRGBA32_B_Shift != IM_COL32_B_SHIFT) ||
				(cmdVersionRcv.mRGBA32_A_Shift != IM_COL32_A_SHIFT) ||
				(cmdVersionRcv.mRGBA32_A_Mask != IM_COL32_A_MASK) )
			{
				pClient->mRGBA32_R_Shift	= cmdVersionRcv.mRGBA32_R_Shift;
				pClient->mRGBA32_G_Shift	= cmdVersionRcv.mRGBA32_G_Shift;
				pClient->mRGBA32_B_Shift	= cmdVersionRcv.mRGBA32_B_Shift;
				pClient->mRGBA32_A_Shift	= cmdVersionRcv.mRGBA32_A_Shift;
				pClient->mRGBA32_A_Mask		= cmdVersionRcv.mRGBA32_A_Mask;
			}
			NetImgui::Internal::StringCopy(pClient->mInfoImguiVerName,		cmdVersionRcv.mImguiVerName);
			NetImgui::Internal::StringCopy(pClient->mInfoNetImguiVerName,	cmdVersionRcv.mNetImguiVerName);
			pClient->SetName(cmdVersionRcv.mClientName);
			pClient->mbFocusOnConnect	= (cmdVersionRcv.mFlags & static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::FocusOnConnect)) != 0;
			return true;
		}
	}

	SetConfigStatus(pClient->mClientConfigID, NetImguiServer::Config::Client::eStatus::Disconnected);
	return false;
}

//=================================================================================================
// Last connection error of each port used by auto connect, to only report it again when it changes.
// Only used by the 'NetworkConnectRequest_Send' thread
//=================================================================================================
struct PortError
{
	std::string	mHostName;
	uint32_t	mPort	= 0;
	std::string	mMessage;
};
static std::vector<PortError>	gPortErrors;

static void PortErrorRemove(const char* hostName, uint32_t port)
{
	for(size_t i(0); i < gPortErrors.size(); ++i)
	{
		if( gPortErrors[i].mPort == port && gPortErrors[i].mHostName == hostName ){
			gPortErrors.erase(gPortErrors.begin() + static_cast<std::ptrdiff_t>(i));
			return;
		}
	}
}

// Return true when this error is different from the last one on this port
static bool PortErrorUpdate(const char* hostName, uint32_t port, const char* message)
{
	for(PortError& portError : gPortErrors)
	{
		if( portError.mPort == port && portError.mHostName == hostName ){
			const bool bChanged	= portError.mMessage != message;
			portError.mMessage	= message;
			return bChanged;
		}
	}
	PortError portError;
	portError.mHostName	= hostName;
	portError.mPort		= port;
	portError.mMessage	= message;
	gPortErrors.push_back(portError);
	return true;
}

//=================================================================================================
// New connection Init request.
// Start new communication thread if handshake sucessfull (returns true)
// 'pConfig' is the configuration used to reach the client, or null when the client connected to us
//=================================================================================================
bool NetworkConnectionNew(NetImgui::Internal::Network::SocketInfo* pClientSocket, RemoteClient::Client* pNewClient, const NetImguiServer::Config::Client* pConfig, bool ConnectForce, bool bUserRequest)
{
	char zErrorMsg[128] = {};
	bool bIsUnknown(false);
#if NETIMGUI_SERVER_APPROVAL_ENABLED
	std::string address;
	if( !pConfig )
	{
		bool bIsThisComputer(false);
		if( !NetImguiServer::App::HAL_GetSocketAddress(pClientSocket, address, bIsThisComputer) )
		{
			static std::atomic_uint32_t sUnknownCount(0); // Can't be recognized next time, always ask
			address = "Unknown #" + std::to_string(++sUnknownCount);
		}
		std::lock_guard<std::mutex> guard(gApprovalsLock);
		const Approval* pApproval	= ApprovalFind(address);
		bIsUnknown					= !bIsThisComputer && !(pApproval && pApproval->mState == Approval::eState::Allowed);
		if( bIsUnknown && pApproval && pApproval->mState == Approval::eState::Refused )
		{
			UI::Log(UI::eLogType::Error, "Refused a client of address '%s', as previously asked by the server user", address.c_str());
			NetImgui::Internal::Network::Disconnect(pClientSocket);
			pNewClient->mbIsFree = true;
			return false;
		}
	}
#endif
	SetConfigStatus(pNewClient->mClientConfigID, NetImguiServer::Config::Client::eStatus::Connecting);
	bool bSuccess = !gbShutdown && Communications_InitializeClient(pClientSocket, pNewClient, ConnectForce, bIsUnknown, zErrorMsg);
#if NETIMGUI_SERVER_APPROVAL_ENABLED
	if( bSuccess && bIsUnknown )
	{
		if( !gbShutdown && ApprovalWaitBegin(address, *pNewClient) )
		{
			UI::Log(UI::eLogType::Info, "Client '%s:%i' (%s) is waiting for the approval of the server user", pNewClient->mConnectHost, pNewClient->mConnectPort, address.c_str());
			pNewClient->mpSocket = pClientSocket;
			gActiveClientThreadCount++; // Before starting the thread, so shutdown always waits on it
			std::thread(Communications_ClientApprovalLoop, pNewClient, address).detach();
			return true;
		}
		NetImgui::Internal::StringCopy(zErrorMsg, "Too many clients are already waiting for an approval");
		bSuccess = false;
	}
#endif

	if (bSuccess && !gbShutdown){
		pNewClient->mpSocket = pClientSocket;
		if( pConfig ){
			ConfigConnectionAdd(*pNewClient, *pConfig);
		}
		char zOrigin[192];
		if( pConfig ){
			PortErrorRemove(pConfig->mHostName, static_cast<uint32_t>(pNewClient->mConnectPort));
			NetImgui::Internal::StringFormat(zOrigin, "%s with config '%s'", bUserRequest ? "Requested by the server user" : "Auto connect", pConfig->mClientName);
		}
		else{
			NetImgui::Internal::StringCopy(zOrigin, "Requested by the client");
		}
		LogConnected(*pNewClient, zOrigin);
		gActiveClientThreadCount++; // Before starting the thread, so shutdown always waits on it
		std::thread(Communications_ClientExchangeLoop, pNewClient).detach();
		return true;
	}
	else{
		NetImgui::Internal::Network::Disconnect(pClientSocket);
		if (!gbShutdown) {
			// Auto connect keeps trying, only report what is new
			const bool bNewError = !pConfig || PortErrorUpdate(pConfig->mHostName, static_cast<uint32_t>(pNewClient->mConnectPort), zErrorMsg);
			if( bNewError || bUserRequest ){
				UI::Log(UI::eLogType::Error, "Could not connect to client '%s:%i' (%s)", pNewClient->mConnectHost, pNewClient->mConnectPort, zErrorMsg);
			}
			pNewClient->mbIsFree = true;
		}
	}
	return false;
}

//=================================================================================================
// Host name and port of a new client, using its numeric address when the name can't be found
//=================================================================================================
static void SetClientHost(RemoteClient::Client& client, NetImgui::Internal::Network::SocketInfo* pSocket)
{
	client.mConnectHost[0]	= 0; // Never keep the one of the previous client using this entry
	client.mConnectPort		= 0;
	if( !NetImguiServer::App::HAL_GetSocketInfo(pSocket, client.mConnectHost, sizeof(client.mConnectHost), client.mConnectPort) )
	{
		std::string address;
		bool bIsThisComputer(false);
		client.mConnectHost[0]	= 0;
		if( NetImguiServer::App::HAL_GetSocketAddress(pSocket, address, bIsThisComputer) ){
			NetImgui::Internal::StringCopy(client.mConnectHost, address.c_str());
		}
	}
}

//=================================================================================================
// Thread waiting on new Client Connection request
//=================================================================================================
void NetworkConnectRequest_Receive()
{
	uint32_t serverPort(0);
	uint32_t serverPortError(0); // Last port reported as unavailable

	gActiveThreadConnectIn = true;
	while( !gbShutdown )
	{
		// Open (and update when needed) listening socket
		if (gListenSocket == nullptr || serverPort != NetImguiServer::Config::Server::sPort)
		{
			NetImgui::Internal::Network::Disconnect(gListenSocket.exchange(nullptr)); // Stop listening on the previous port
			serverPort		= NetImguiServer::Config::Server::sPort;
			gListenSocket	= NetImgui::Internal::Network::ListenStart(serverPort);
			if( gListenSocket.load() == nullptr )
			{
				if( serverPortError != serverPort ){
					UI::Log(UI::eLogType::Error, "Unable to accept clients on port: %u (Will keep trying)", serverPort);
				}
				serverPortError = serverPort;
				std::this_thread::sleep_for(std::chrono::milliseconds(500)); // Reduce Server listening socket open attempt frequency
			}
			else{
				UI::Log(UI::eLogType::Info, "Waiting for clients on port: %u", serverPort);
				serverPortError = 0;
			}
		}

		// Detect connection request from Clients
		if( gListenSocket.load() != nullptr )
		{
			NetImgui::Internal::Network::SocketInfo* pClientSocket = NetImgui::Internal::Network::ListenConnect(gListenSocket.load());
			if( pClientSocket )
			{
				uint32_t freeIndex = RemoteClient::Client::GetFreeIndex();
				if( freeIndex != RemoteClient::Client::kInvalidClient )
				{
					RemoteClient::Client& newClient	= RemoteClient::Client::Get(freeIndex);
					newClient.mClientConfigID		= NetImguiServer::Config::Client::kInvalidRuntimeID;
					newClient.mClientIndex			= freeIndex;
					SetClientHost(newClient, pClientSocket);
					NetworkConnectionNew(pClientSocket, &newClient, nullptr, false, false);
				}
				else{
					UI::Log(UI::eLogType::Error, "Could not connect to client (Too many connections on server already)");
					NetImgui::Internal::Network::Disconnect(pClientSocket);
				}
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
	}
	NetImgui::Internal::Network::SocketInfo* socketDisconnect = gListenSocket.exchange(nullptr);
	NetImgui::Internal::Network::Disconnect(socketDisconnect);
	gActiveThreadConnectIn = false;
}

//=================================================================================================
// Ports that auto connect leaves alone for some time, after an unsuccessful attempt. Kept per port to
// let the other ones be tried without waiting. Only used by the 'NetworkConnectRequest_Send' thread
//=================================================================================================
struct PortDelay
{
	std::string								mHostName;
	uint32_t								mPort	= 0;
	std::chrono::steady_clock::time_point	mEndTime;
};
static std::vector<PortDelay>	gPortDelays;

static void PortDelayRemove(const char* hostName, uint32_t port)
{
	for(size_t i(gPortDelays.size()); i > 0; --i)
	{
		const PortDelay& delay = gPortDelays[i-1];
		if( delay.mPort == port && delay.mHostName == hostName ){
			gPortDelays.erase(gPortDelays.begin() + static_cast<std::ptrdiff_t>(i-1));
		}
	}
}

static void PortDelayAdd(const char* hostName, uint32_t port, std::chrono::seconds duration)
{
	PortDelayRemove(hostName, port);
	PortDelay delay;
	delay.mHostName	= hostName;
	delay.mPort		= port;
	delay.mEndTime	= std::chrono::steady_clock::now() + duration;
	gPortDelays.push_back(delay);
}

static bool IsPortDelayed(const char* hostName, uint32_t port)
{
	for(const PortDelay& delay : gPortDelays){
		if( delay.mPort == port && delay.mHostName == hostName ){
			return std::chrono::steady_clock::now() < delay.mEndTime;
		}
	}
	return false;
}

// This port is the one assigned to another configuration, that will connect to it automatically
static bool IsPortAssignedToOther(const NetImguiServer::Config::Client& config, uint32_t port)
{
	NetImguiServer::Config::Client other;
	for(uint32_t i(0); NetImguiServer::Config::Client::GetConfigByIndex(i, other); ++i){
		if( other.mRuntimeID != config.mRuntimeID && other.mConnectAuto && other.mHostPort == port && strcmp(other.mHostName, config.mHostName) == 0 ){
			return true;
		}
	}
	return false;
}

static bool IsStatusRefused(NetImguiServer::Config::Client::eStatus status)
{
	using eStatus = NetImguiServer::Config::Client::eStatus;
	return status == eStatus::Available || status == eStatus::ErrorBusy || status == eStatus::ErrorVer;
}

//=================================================================================================
// Configuration looking for its clients
//=================================================================================================
struct ConfigAttempt
{
	using eStatus = NetImguiServer::Config::Client::eStatus;
	NetImguiServer::Config::Client		mConfig;
	bool								mbUserRequest	= false;
	bool								mbAnswered		= false;					// Found something on 1 of the ports
	bool								mbCompleted		= false;					// Not interested in other clients
	eStatus								mRefusedStatus	= eStatus::Disconnected;	// Why a client refused the connection
	uint32_t							mRefusedPort	= 0;
};

//=================================================================================================
// Connection attempt to 1 of the ports a client could be waiting on
//=================================================================================================
struct PortAttempt
{
	std::thread							mThread;
	ConfigAttempt*						mpConfigAttempt	= nullptr;
	uint32_t							mPort			= 0;
	::Network::SocketInfo*				mpSocket		= nullptr;	// Only valid to use once 'mbDone' is true
	bool								mbSlow			= false;	// Same
	std::atomic_bool					mbDone			= {false};
	bool								mbProcessed		= false;
};

//=================================================================================================
// Something answered on this port, start communicating with it when it's a client accepting us
//=================================================================================================
static void NetworkConnectToPort(ConfigAttempt& configAttempt, ::Network::SocketInfo* pSocket, uint32_t port)
{
	using eStatus = NetImguiServer::Config::Client::eStatus;
	const NetImguiServer::Config::Client& config	= configAttempt.mConfig;
	configAttempt.mbAnswered						= true;

	const uint32_t freeIndex = RemoteClient::Client::GetFreeIndex();
	if( freeIndex == RemoteClient::Client::kInvalidClient ){
		const char* zErrorMsg	= "Too many connections on server already";
		const bool bNewError	= PortErrorUpdate(config.mHostName, port, zErrorMsg);
		if( bNewError || configAttempt.mbUserRequest ){
			UI::Log(UI::eLogType::Error, "Could not connect to client '%s:%u' (%s)", config.mHostName, port, zErrorMsg);
		}
		::Network::Disconnect(pSocket);
		PortDelayAdd(config.mHostName, port, std::chrono::seconds(5));
		return;
	}

	RemoteClient::Client& newClient	= RemoteClient::Client::Get(freeIndex);
	NetImgui::Internal::StringCopy(newClient.mInfoName, config.mClientName);
	newClient.mClientConfigID		= config.mRuntimeID;
	newClient.mConfigClientNumber	= GetFreeConfigClientNumber(config.mRuntimeID);
	newClient.mClientIndex			= freeIndex;
	SetClientHost(newClient, pSocket);
	newClient.mConnectPort			= static_cast<int>(port);
	NetImguiServer::Config::Client::SetProperty_ConnectPort(config.mRuntimeID, port); // Before the status reports a refusal
	if( NetworkConnectionNew(pSocket, &newClient, &config, config.mConnectForce, configAttempt.mbUserRequest) )
	{
		PortDelayRemove(config.mHostName, port);
		configAttempt.mbCompleted = config.mConnectForce; // Never take over more than 1 client
		return;
	}

	// Remember why it was refused, in case there is no other client. One that can be taken over is more useful to report
	NetImguiServer::Config::Client configUpdated;
	const bool bFound		= NetImguiServer::Config::Client::GetConfigByID(config.mRuntimeID, configUpdated);
	const eStatus status	= bFound ? configUpdated.mConnectStatus : eStatus::Disconnected;
	const bool bRefused		= IsStatusRefused(status);
	if( bRefused && (configAttempt.mRefusedStatus == eStatus::Disconnected || (configAttempt.mRefusedStatus != eStatus::Available && status == eStatus::Available)) )
	{
		configAttempt.mRefusedStatus	= status;
		configAttempt.mRefusedPort		= port;
	}
	PortDelayAdd(config.mHostName, port, std::chrono::seconds(bRefused ? 30 : 5));
}

//=================================================================================================
// Connect to every clients waiting on a range of ports of these configurations, that we are not
// connected to yet. A range of '0 to 0' only looks at the port assigned to each configuration.
// Ports are tried at the same time, since Windows takes more than 1 second to refuse a connection,
// and testing them one after the other would delay the detection of new clients.
//=================================================================================================
static void NetworkConnectToClients(std::vector<ConfigAttempt>& configAttempts, uint32_t portOffsetFirst, uint32_t portOffsetLast)
{
	using eStatus = NetImguiServer::Config::Client::eStatus;
	constexpr size_t kActiveMax		= 64;								// Limit how many threads are running at once
	constexpr auto kPortOrderDelay	= std::chrono::milliseconds(50);	// Give a chance to lower ports to answer first
	constexpr auto kSlowDuration	= std::chrono::milliseconds(2500);	// More than the connection timeouts, host name can't be resolved
	std::vector<std::unique_ptr<PortAttempt>> attempts;

	//---------------------------------------------------------------------------------------------
	// Find the ports to look at
	//---------------------------------------------------------------------------------------------
	for(ConfigAttempt& configAttempt : configAttempts)
	{
		const NetImguiServer::Config::Client& config = configAttempt.mConfig;

		// Keep reporting the last refusal, until its port is looked at again
		if( IsStatusRefused(config.mConnectStatus) && config.IsPortInRange(config.mConnectPort) ){
			configAttempt.mRefusedStatus	= config.mConnectStatus;
			configAttempt.mRefusedPort		= config.mConnectPort;
		}

		// When taking over a client, only do it on the one that was reported to the user
		const bool bPortKnown = config.mConnectForce && config.IsPortInRange(config.mConnectPort);
		for(uint32_t offset(portOffsetFirst); offset <= portOffsetLast; ++offset)
		{
			const uint32_t port = config.mHostPort + offset;
			if( (bPortKnown && port != config.mConnectPort) || (!configAttempt.mbUserRequest && IsPortDelayed(config.mHostName, port)) ){
				continue;
			}
			if( port == configAttempt.mRefusedPort ){
				configAttempt.mRefusedStatus	= eStatus::Disconnected;
				configAttempt.mRefusedPort		= 0;
			}

			// Same port can be used by several configurations, but a client only accepts 1 connection
			bool bSkip = port > 0xFFFF || port == NetImguiServer::Config::Server::sPort || IsPortConnected(config.mHostName, port);
			bSkip |= offset > 0 && !configAttempt.mbUserRequest && IsPortAssignedToOther(config, port);
			for(size_t i(0); !bSkip && i < attempts.size(); ++i){
				bSkip = attempts[i]->mPort == port && strcmp(attempts[i]->mpConfigAttempt->mConfig.mHostName, config.mHostName) == 0;
			}
			if( !bSkip ){
				attempts.push_back(std::make_unique<PortAttempt>());
				attempts.back()->mpConfigAttempt	= &configAttempt;
				attempts.back()->mPort				= port;
			}
		}
		SetConfigStatus(config.mRuntimeID, configAttempt.mRefusedStatus);
	}

	//---------------------------------------------------------------------------------------------
	// Process each port as soon as we know if there's a client using it
	//---------------------------------------------------------------------------------------------
	const auto startTime = std::chrono::steady_clock::now();
	size_t startedCount(0), processedCount(0);
	while( processedCount < attempts.size() && !gbShutdown )
	{
		for(; startedCount < attempts.size() && startedCount - processedCount < kActiveMax; ++startedCount)
		{
			PortAttempt* pAttempt	= attempts[startedCount].get();
			pAttempt->mThread		= std::thread([pAttempt, kSlowDuration]()
			{
				const auto connectTime	= std::chrono::steady_clock::now();
				pAttempt->mpSocket		= ::Network::Connect(pAttempt->mpConfigAttempt->mConfig.mHostName, pAttempt->mPort);
				pAttempt->mbSlow		= std::chrono::steady_clock::now() - connectTime > kSlowDuration;
				pAttempt->mbDone		= true;
			});
		}

		PortAttempt* pReady	= nullptr;
		bool bLowerRemaining(false);
		for(size_t i(0); i < startedCount && !pReady; ++i)
		{
			const bool bWaitForLower	= bLowerRemaining && std::chrono::steady_clock::now() - startTime < kPortOrderDelay;
			bLowerRemaining				|= !attempts[i]->mbProcessed;
			if( !bWaitForLower && !attempts[i]->mbProcessed && attempts[i]->mbDone ){
				pReady = attempts[i].get();
			}
		}

		if( !pReady ){
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			continue;
		}

		pReady->mbProcessed = true;
		++processedCount;
		ConfigAttempt& configAttempt = *pReady->mpConfigAttempt;
		if( !pReady->mpSocket )
		{
			// Client is gone, the next one using this port could fail for the same reason
			PortErrorRemove(configAttempt.mConfig.mHostName, pReady->mPort);

			// Other configurations are waiting on this one, don't let it slow them down every time
			if( pReady->mbSlow ){
				PortDelayAdd(configAttempt.mConfig.mHostName, pReady->mPort, std::chrono::seconds(10));
			}
		}
		else if( configAttempt.mbCompleted ){
			::Network::Disconnect(pReady->mpSocket);
		}
		else{
			NetworkConnectToPort(configAttempt, pReady->mpSocket, pReady->mPort);
		}
	}

	//---------------------------------------------------------------------------------------------
	// Report the result
	//---------------------------------------------------------------------------------------------
	for(const ConfigAttempt& configAttempt : configAttempts)
	{
		// Auto connect keeps trying until there is a client, only report the attempts asked by the user
		const NetImguiServer::Config::Client& config = configAttempt.mConfig;
		if( configAttempt.mbUserRequest && !configAttempt.mbAnswered && !gbShutdown ){
			UI::Log(UI::eLogType::Error, "No client waiting for a connection at '%s', ports %u to %u", config.mHostName, config.mHostPort, config.mHostPort + NETIMGUI_CLIENT_PORT_RETRY);
		}
		if( configAttempt.mRefusedPort != 0 ){
			NetImguiServer::Config::Client::SetProperty_ConnectPort(config.mRuntimeID, configAttempt.mRefusedPort);
		}
		SetConfigStatus(config.mRuntimeID, configAttempt.mRefusedStatus);
	}

	// Release the unused connections, when interrupted by a shutdown
	for(size_t i(0); i < startedCount; ++i)
	{
		attempts[i]->mThread.join();
		if( !attempts[i]->mbProcessed ){
			::Network::Disconnect(attempts[i]->mpSocket);
		}
	}
}

//=================================================================================================
// Thread trying to reach out new Clients with a connection
//
// Clients use one of the next ports when the one they want is taken. Since most of them are expected
// on the port assigned to their configuration, auto connect alternates between:
//	- The assigned port of every configurations
//	- The next ports of every configurations
//=================================================================================================
void NetworkConnectRequest_Send()
{
	bool bNextPorts(false);
	std::vector<uint32_t> samePortConfigs; // Already reported as unable to connect
	gActiveThreadConnectOut = true;
	while( !gbShutdown )
	{
		std::vector<uint32_t> samePortConfigsNew;
		std::vector<ConfigAttempt> userAttempts, autoAttempts;
		ConfigAttempt configAttempt;
		NetImguiServer::Config::Client& config = configAttempt.mConfig;
		for(uint32_t i(0); NetImguiServer::Config::Client::GetConfigByIndex(i, config); ++i)
		{
			configAttempt.mbUserRequest = config.IsConnectReady();
			if( configAttempt.mbUserRequest ){
				NetImguiServer::Config::Client::SetProperty_ConnectRequest(config.mRuntimeID, false, false);	// Reset the Connection request, we are processing it
			}

			// Would end up connecting to ourself
			if( config.mHostPort == NetImguiServer::Config::Server::sPort )
			{
				const bool bReported = std::find(samePortConfigs.begin(), samePortConfigs.end(), config.mRuntimeID) != samePortConfigs.end();
				if( configAttempt.mbUserRequest || (config.mConnectAuto && !bReported) ){
					UI::Log(UI::eLogType::Error, "Config '%s' can't be used to connect, its port %u is the one used by this server to wait for clients", config.mClientName, config.mHostPort);
				}
				if( configAttempt.mbUserRequest || config.mConnectAuto ){
					samePortConfigsNew.push_back(config.mRuntimeID);
				}
				continue;
			}
			if( configAttempt.mbUserRequest ){
				userAttempts.push_back(configAttempt);
			}
			else if( config.IsAutoConnectReady() ){
				autoAttempts.push_back(configAttempt);
			}
		}

		samePortConfigs.swap(samePortConfigsNew);

		// User is waiting on the result, look at every ports right away
		if( !userAttempts.empty() ){
			NetworkConnectToClients(userAttempts, 0, NETIMGUI_CLIENT_PORT_RETRY);
		}
		if( !autoAttempts.empty() ){
			NetworkConnectToClients(autoAttempts, bNextPorts ? 1 : 0, bNextPorts ? NETIMGUI_CLIENT_PORT_RETRY : 0);
			bNextPorts = !bNextPorts;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(500)); // There's already a wait time in Connect attempt, so no need to sleep for too long here
	}
	gActiveThreadConnectOut = false;
}

//=================================================================================================
// Initialize Networking and start listening thread
//=================================================================================================
bool Startup()
{
	// Relying on shared network implementation for Winsock Init
	if( !NetImgui::Internal::Network::Startup() ){
		return false;
	}

	gbShutdown					= false;
	gConfigConnections.clear();
	gPortDelays.clear();
	gPortErrors.clear();
#if NETIMGUI_SERVER_APPROVAL_ENABLED
	gApprovals.clear();
#endif
	gActiveClientThreadCount	= 0;
	std::thread(NetworkConnectRequest_Receive).detach();
	std::thread(NetworkConnectRequest_Send).detach();
	return true;
}

//=================================================================================================
// Send signal to terminate all communications and wait until all client have been released
//=================================================================================================
void Shutdown()
{
	gbShutdown = true;
	// Client threads can be waiting on the main thread (full texture queue), that is now waiting on them
	for(uint32_t i(0); i < RemoteClient::Client::GetCountMax(); ++i){
		RemoteClient::Client::Get(i).mbDisconnectPending = true;
	}
	NetImgui::Internal::Network::SocketInfo* socketDisconnect = gListenSocket.exchange(nullptr);
	NetImgui::Internal::Network::Disconnect(socketDisconnect);
	// Note: Connection threads are tested first, they can add a client thread until they terminate
	while( gActiveThreadConnectIn || gActiveThreadConnectOut || gActiveClientThreadCount > 0 ){
		std::this_thread::yield();
	}

	NetImgui::Internal::Network::Shutdown();
}

//=================================================================================================
// True when we are listening for client's connection requests
//=================================================================================================
bool IsWaitingForConnection()
{
	return gListenSocket.load() != nullptr;
}

//=================================================================================================
// Total amount of data sent to clients since start
//=================================================================================================
uint64_t GetStatsDataSent()
{
	return gStatsDataSent;
}

//=================================================================================================
// Total amount of data received from clients since start
//=================================================================================================
uint64_t GetStatsDataRcvd()
{
	return gStatsDataRcvd;
}

}} // namespace NetImguiServer { namespace Network
