#include "Private/NetImgui_WarningDisableStd.h"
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
static bool						gbShutdown(false);				// Set to true when NetImguiServer exiting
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
		UI::Log(UI::eLogType::Error, "Received an invalid texture from client '%s:%i'", Client.mConnectHost, Client.mConnectPort);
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
// Receive every commands sent by remote client and process them
//=================================================================================================
void Communications_Incoming(RemoteClient::Client& Client)
{
	if( ::Network::DataReceivePending(Client.mpSocket) )
	{
		NetImgui::Internal::Network::CommandReceive(Client.mpSocket, Client.mPendingRcv, Client.mCmdHeaderRcv);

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
					// Commands not received in main loop, by Server
					case NetImgui::Internal::CmdHeader::eCommands::Version:
					case NetImgui::Internal::CmdHeader::eCommands::Input:
					case NetImgui::Internal::CmdHeader::eCommands::Count:	break;
				}
			}

			// Reset pending read
			if( Client.mPendingRcv.IsError() ){
				Client.mbDisconnectPending = true;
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
				Client.mbDisconnectPending = true;
			}
			Client.mStatsDataSent += Client.mPendingSend.pCommand->mSize;
			NetImgui::Internal::Network::CommandEndPendingCom(Client.mPendingSend);
		}
	}

	if( Client.mPendingSend.IsIdle() )
	{
		NetImgui::Internal::CmdClipboard* pClipboardCmd = Client.TakePendingClipboard();
		if( pClipboardCmd ){
			pClipboardCmd->ToOffsets();
			Client.mPendingSend.pCommand				= pClipboardCmd;
			Client.mPendingSend.bAutoFree				= true;
		}
	}

	if( Client.mPendingSend.IsIdle() )
	{
		NetImgui::Internal::CmdInput* pInputCmd			= Client.TakePendingInput();
		Client.mPendingSend.pCommand					= pInputCmd;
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
void Communications_ClientExchangeLoop(RemoteClient::Client* pClient)
{
	gActiveClientThreadCount++;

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
	UI::Log(UI::eLogType::Info, "Disconnected from client '%s:%i'", pClient->mConnectHost, pClient->mConnectPort);
	pClient->Release();
	gActiveClientThreadCount--;
}

//=================================================================================================
// Establish connection with Remote Client
// Makes sure that Server/Client are compatible. When they are not, 'zErrorMsg' receives the reason
//=================================================================================================
bool Communications_InitializeClient(NetImgui::Internal::Network::SocketInfo* pClientSocket, RemoteClient::Client* pClient, bool ConnectForce, char (&zErrorMsg)[128])
{
	NetImgui::Internal::StringCopy(zErrorMsg, "Connection lost before the client answered");
	NetImgui::Internal::CmdVersion cmdVersionSend, cmdVersionRcv;
	NetImgui::Internal::PendingCom PendingRcv, PendingSend;

	//---------------------------------------------------------------------------------------------
	// Handshake confirming connection validity
	//---------------------------------------------------------------------------------------------
	NetImgui::Internal::StringCopy(cmdVersionSend.mClientName, NetImguiServer::App::HAL_GetServerName());
	const bool ConnectExclusive	= NetImguiServer::Config::Client::GetProperty_BlockTakeover(pClient->mClientConfigID);
	cmdVersionSend.mFlags		|= ConnectExclusive ? static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::ConnectExclusive) : 0;
	cmdVersionSend.mFlags		|= ConnectForce ? static_cast<uint8_t>(NetImgui::Internal::CmdVersion::eFlags::ConnectForce) : 0;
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
// New connection Init request.
// Start new communication thread if handshake sucessfull (returns true)
//=================================================================================================
bool NetworkConnectionNew(NetImgui::Internal::Network::SocketInfo* pClientSocket, RemoteClient::Client* pNewClient, const NetImguiServer::Config::Client* pConfig, bool ConnectForce)
{
	char zErrorMsg[128] = {};
	SetConfigStatus(pNewClient->mClientConfigID, NetImguiServer::Config::Client::eStatus::Connecting);
	const bool bSuccess = !gbShutdown && Communications_InitializeClient(pClientSocket, pNewClient, ConnectForce, zErrorMsg);

	if (bSuccess && !gbShutdown){
		pNewClient->mpSocket = pClientSocket;
		if( pConfig ){
			ConfigConnectionAdd(*pNewClient, *pConfig);
		}
		UI::Log(UI::eLogType::Info, "Connected to client '%s:%i' (%s)", pNewClient->mConnectHost, pNewClient->mConnectPort, pNewClient->mInfoName);
		std::thread(Communications_ClientExchangeLoop, pNewClient).detach();
		return true;
	}
	else{
		NetImgui::Internal::Network::Disconnect(pClientSocket);
		if (!gbShutdown) {
			pNewClient->mbIsFree = true;
			UI::Log(UI::eLogType::Error, "Could not connect to client '%s:%i' (%s)", pNewClient->mConnectHost, pNewClient->mConnectPort, zErrorMsg);
		}
	}
	return false;
}

//=================================================================================================
// Thread waiting on new Client Connection request
//=================================================================================================
void NetworkConnectRequest_Receive()
{
	uint32_t serverPort(0);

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
				UI::Log(UI::eLogType::Error, "Unable to accept clients on port: %u", serverPort);
				std::this_thread::sleep_for(std::chrono::milliseconds(500)); // Reduce Server listening socket open attempt frequency
			}
			else{
				UI::Log(UI::eLogType::Info, "Waiting for clients on port: %u", serverPort);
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
					NetImguiServer::App::HAL_GetSocketInfo(pClientSocket, newClient.mConnectHost, sizeof(newClient.mConnectHost), newClient.mConnectPort);
					NetworkConnectionNew(pClientSocket, &newClient, nullptr, false);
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
// Connection attempt to 1 of the ports a client could be waiting on
//=================================================================================================
struct PortAttempt
{
	std::thread							mThread;
	uint32_t							mPort		= 0;
	::Network::SocketInfo*				mpSocket	= nullptr;	// Only valid to use once 'mbDone' is true
	std::atomic_bool					mbDone		= {false};
	bool								mbProcessed	= false;
	bool								mbProbe		= false;	// Only check if there's still a client, without connecting to it
};

//=================================================================================================
// True when another configuration can reach the same client, but the user asked to be disconnected from it
//=================================================================================================
bool IsPortSuspendedByOtherConfig(const NetImguiServer::Config::Client& config, uint32_t port)
{
	NetImguiServer::Config::Client other;
	for(uint32_t i(0); NetImguiServer::Config::Client::GetConfigByIndex(i, other); ++i)
	{
		if( other.mRuntimeID != config.mRuntimeID && other.IsPortSuspended(port) && strcmp(other.mHostName, config.mHostName) == 0 ){
			return true;
		}
	}
	return false;
}

//=================================================================================================
// Connect to every clients of this configuration that we are not connected to yet. Clients use one
// of the next ports when the one they want is taken, so these are also looked at.
// Every ports are tried at the same time, since Windows takes more than 1 second to refuse a
// connection, and testing them one after the other would delay the detection of new clients.
//=================================================================================================
void NetworkConnectToClientConfig(const NetImguiServer::Config::Client& config, bool bUserRequest, bool bConnectForce)
{
	using eStatus = NetImguiServer::Config::Client::eStatus;
	constexpr uint32_t kPortCount	= 1 + NETIMGUI_CLIENT_PORT_RETRY;
	constexpr auto kPortOrderDelay	= std::chrono::milliseconds(50); // Give a chance to lower ports to answer first
	PortAttempt attempts[kPortCount];
	uint32_t attemptCount(0);

	// When taking over a client, only do it on the one that was reported to the user
	const bool bPortKnown = bConnectForce && config.IsPortInRange(config.mConnectPort);
	for(uint32_t i(0); i < kPortCount; ++i)
	{
		const uint32_t port = config.mHostPort + i;
		if( port > 0xFFFF || port == NetImguiServer::Config::Server::sPort ||
			(bPortKnown && port != config.mConnectPort) ||
			(!bUserRequest && IsPortSuspendedByOtherConfig(config, port)) ||
			IsPortConnected(config.mHostName, port) ){
			continue;
		}
		PortAttempt& attempt	= attempts[attemptCount++];
		attempt.mPort			= port;
		attempt.mbProbe			= !bUserRequest && config.IsPortSuspended(port);
		attempt.mThread			= std::thread([&attempt, &config]()
		{
			attempt.mpSocket	= ::Network::Connect(config.mHostName, attempt.mPort);
			attempt.mbDone		= true;
		});
	}

	//---------------------------------------------------------------------------------------------
	// Process each port as soon as we know if there's a client using it
	//---------------------------------------------------------------------------------------------
	const auto startTime	= std::chrono::steady_clock::now();
	bool bRemaining(attemptCount > 0);
	bool bAnswered(false);
	eStatus refusedStatus	= eStatus::Disconnected;
	uint32_t refusedPort	= 0;
	while( bRemaining && !gbShutdown )
	{
		PortAttempt* pReady	= nullptr;
		bRemaining			= false;
		for(uint32_t i(0); i < attemptCount && !pReady; ++i)
		{
			const bool bWaitForLower	= bRemaining && std::chrono::steady_clock::now() - startTime < kPortOrderDelay;
			bRemaining					|= !attempts[i].mbProcessed;
			if( !bWaitForLower && !attempts[i].mbProcessed && attempts[i].mbDone ){
				pReady = &attempts[i];
			}
		}

		if( !pReady ){
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			continue;
		}

		pReady->mbProcessed = true;
		// Client disconnected by user: resume auto connection once it stops listening
		if( pReady->mbProbe )
		{
			::Network::Disconnect(pReady->mpSocket);
			if( !pReady->mpSocket ){
				NetImguiServer::Config::Client::SetProperty_PortSuspended(config.mRuntimeID, pReady->mPort, false);
			}
			continue;
		}
		if( !pReady->mpSocket ){
			continue;
		}
		bAnswered = true;

		const uint32_t freeIndex = RemoteClient::Client::GetFreeIndex();
		if( freeIndex == RemoteClient::Client::kInvalidClient ){
			UI::Log(UI::eLogType::Error, "Could not connect to client (Too many connections on server already)");
			::Network::Disconnect(pReady->mpSocket);
			break;
		}

		RemoteClient::Client& newClient	= RemoteClient::Client::Get(freeIndex);
		NetImgui::Internal::StringCopy(newClient.mInfoName, config.mClientName);
		newClient.mClientConfigID		= config.mRuntimeID;
		newClient.mConfigClientNumber	= GetFreeConfigClientNumber(config.mRuntimeID);
		newClient.mClientIndex			= freeIndex;
		NetImguiServer::App::HAL_GetSocketInfo(pReady->mpSocket, newClient.mConnectHost, sizeof(newClient.mConnectHost), newClient.mConnectPort);
		newClient.mConnectPort			= static_cast<int>(pReady->mPort);
		NetImguiServer::Config::Client::SetProperty_ConnectPort(config.mRuntimeID, pReady->mPort); // Before the status reports a refusal
		if( NetworkConnectionNew(pReady->mpSocket, &newClient, &config, bConnectForce) )
		{
			if( bConnectForce ){
				break; // Never take over more than 1 client
			}
			continue;
		}

		// Remember why it was refused, in case there is no other client. One that can be taken over is more useful to report
		NetImguiServer::Config::Client configUpdated;
		if( NetImguiServer::Config::Client::GetConfigByID(config.mRuntimeID, configUpdated) )
		{
			const eStatus status	= configUpdated.mConnectStatus;
			const bool bRefused		= status == eStatus::Available || status == eStatus::ErrorBusy || status == eStatus::ErrorVer;
			if( bRefused && (refusedStatus == eStatus::Disconnected || (refusedStatus != eStatus::Available && status == eStatus::Available)) )
			{
				refusedStatus	= status;
				refusedPort		= pReady->mPort;
			}
		}
	}

	// Auto connect keeps trying until there is a client, only report the attempts asked by the user
	if( bUserRequest && !bAnswered && !gbShutdown ){
		UI::Log(UI::eLogType::Error, "No client waiting for a connection at '%s', ports %u to %u", config.mHostName, config.mHostPort, config.mHostPort + NETIMGUI_CLIENT_PORT_RETRY);
	}
	if( refusedPort != 0 ){
		NetImguiServer::Config::Client::SetProperty_ConnectPort(config.mRuntimeID, refusedPort);
	}
	SetConfigStatus(config.mRuntimeID, refusedStatus);

	//---------------------------------------------------------------------------------------------
	// Release the unused connections
	//---------------------------------------------------------------------------------------------
	for(uint32_t i(0); i < attemptCount; ++i)
	{
		attempts[i].mThread.join();
		if( !attempts[i].mbProcessed ){
			::Network::Disconnect(attempts[i].mpSocket);
		}
	}
}

//=================================================================================================
// Thread trying to reach out new Clients with a connection
//=================================================================================================
void NetworkConnectRequest_Send()
{
	uint64_t loopIndex(0);
	NetImguiServer::Config::Client clientConfig;
	gActiveThreadConnectOut = true;
	while( !gbShutdown )
	{
		// Find next client configuration to attempt connection to
		uint64_t configCount	= static_cast<uint64_t>(NetImguiServer::Config::Client::GetConfigCount());
		uint32_t configIdx		= configCount ? static_cast<uint32_t>(loopIndex++ % configCount) : 0;
		if( NetImguiServer::Config::Client::GetConfigByIndex(configIdx, clientConfig) && clientConfig.mHostPort != NetImguiServer::Config::Server::sPort )
		{
			const bool bUserRequest = clientConfig.IsConnectReady();
			if( bUserRequest || clientConfig.IsAutoConnectReady() )
			{
				NetImguiServer::Config::Client::SetProperty_ConnectRequest(clientConfig.mRuntimeID, false, false);	// Reset the Connection request, we are processing it
				SetConfigStatus(clientConfig.mRuntimeID, NetImguiServer::Config::Client::eStatus::Disconnected);
				NetworkConnectToClientConfig(clientConfig, bUserRequest, clientConfig.mConnectForce);
			}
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
	NetImgui::Internal::Network::SocketInfo* socketDisconnect = gListenSocket.exchange(nullptr);
	NetImgui::Internal::Network::Disconnect(socketDisconnect);
	while( gActiveClientThreadCount > 0 || gActiveThreadConnectIn || gActiveThreadConnectOut ){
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
