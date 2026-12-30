#include "NetImgui_Shared.h"

#if NETIMGUI_ENABLED
#include "NetImgui_WarningDisable.h"
#include "NetImgui_Client.h"
#include "NetImgui_Network.h"
#include "NetImgui_CmdPackets.h"

namespace NetImgui { namespace Internal { namespace Client
{

// How long the communication thread idles when there is nothing to send or
// receive. Only reached when both directions are quiet, so it never delays a transfer.
constexpr unsigned int kComIdleSleepMs = 1;

//=================================================================================================
// SAVED IMGUI CONTEXT
// Because we overwrite some Imgui context IO values, we save them before makign any change
// and restore them after detecting a disconnection
//=================================================================================================
void SavedImguiContext::Save(ImGuiContext* copyFrom)
{
	ScopedImguiContext scopedContext(copyFrom);
	ImGuiIO& sourceIO		= ImGui::GetIO();
	mSavedContext			= true;
	mConfigFlags			= sourceIO.ConfigFlags;
	mBackendFlags			= sourceIO.BackendFlags;
	mBackendPlatformName	= sourceIO.BackendPlatformName;
	mBackendRendererName	= sourceIO.BackendRendererName;
	mDrawMouse				= sourceIO.MouseDrawCursor;
#if NETIMGUI_HAS_VIEWPORT_DPI
	mAutoDPIConfig			= sourceIO.ConfigDpiScaleFonts;
#endif
#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
	mOldFontGeneratedSize	= sourceIO.Fonts->Fonts.Size > 0 ? sourceIO.Fonts->Fonts[0]->FontSize : 13.f; // Save size to restore the font to original size
	mOldFontGlobalScale		= sourceIO.FontGlobalScale;
#endif

#if IMGUI_VERSION_NUM < 18700
	memcpy(mKeyMap, sourceIO.KeyMap, sizeof(mKeyMap));
#endif
#if IMGUI_VERSION_NUM < 19110
	mGetClipboardTextFn			= sourceIO.GetClipboardTextFn;
	mSetClipboardTextFn			= sourceIO.SetClipboardTextFn;
	mClipboardUserData			= sourceIO.ClipboardUserData;
#else
	ImGuiPlatformIO& plaformIO	= ImGui::GetPlatformIO();
	mGetClipboardTextFn			= plaformIO.Platform_GetClipboardTextFn;
	mSetClipboardTextFn			= plaformIO.Platform_SetClipboardTextFn;
	mClipboardUserData			= plaformIO.Platform_ClipboardUserData;
#endif
}

void SavedImguiContext::Restore(ImGuiContext* copyTo)
{
	ScopedImguiContext scopedContext(copyTo);
	ImGuiIO& destIO				= ImGui::GetIO();
	mSavedContext				= false;
	destIO.ConfigFlags			= mConfigFlags;
	destIO.BackendFlags			= mBackendFlags;
	destIO.BackendPlatformName	= mBackendPlatformName;
	destIO.BackendRendererName	= mBackendRendererName;
	destIO.MouseDrawCursor		= mDrawMouse;
#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
	destIO.FontGlobalScale		= mOldFontGlobalScale;
#endif
#if NETIMGUI_HAS_VIEWPORT_DPI
	destIO.ConfigDpiScaleFonts	= mAutoDPIConfig;
#endif
#if IMGUI_VERSION_NUM < 18700
	memcpy(destIO.KeyMap, mKeyMap, sizeof(destIO.KeyMap));
#endif
#if IMGUI_VERSION_NUM < 19110
	destIO.GetClipboardTextFn				= mGetClipboardTextFn;
	destIO.SetClipboardTextFn				= mSetClipboardTextFn;
	destIO.ClipboardUserData				= mClipboardUserData;
#else
	ImGuiPlatformIO& plaformIO				= ImGui::GetPlatformIO();
	plaformIO.Platform_GetClipboardTextFn	= mGetClipboardTextFn;
	plaformIO.Platform_SetClipboardTextFn	= mSetClipboardTextFn;
	plaformIO.Platform_ClipboardUserData	= mClipboardUserData;
#endif
}

//=================================================================================================
// GET CLIPBOARD
// Content received from the Server
//=================================================================================================
#if IMGUI_VERSION_NUM < 19110
static const char* GetClipboardTextFn_NetImguiImpl(void* user_data_ctx)
{
	const ClientInfo* pClient = reinterpret_cast<const ClientInfo*>(user_data_ctx);
	return pClient && pClient->mpCmdClipboard ? pClient->mpCmdClipboard->mContentUTF8.Get() : nullptr;
}
#else
static const char* GetClipboardTextFn_NetImguiImpl(ImGuiContext* ctx)
{
	ScopedImguiContext scopedContext(ctx);
	const ClientInfo* pClient = reinterpret_cast<const ClientInfo*>(ImGui::GetPlatformIO().Platform_ClipboardUserData);
	return pClient && pClient->mpCmdClipboard ? pClient->mpCmdClipboard->mContentUTF8.Get() : nullptr;
}
#endif

//=================================================================================================
// SET CLIPBOARD
//=================================================================================================
#if IMGUI_VERSION_NUM < 19110
static void SetClipboardTextFn_NetImguiImpl(void* user_data_ctx, const char* text)
{
	if(user_data_ctx){
		ClientInfo* pClient				= reinterpret_cast<ClientInfo*>(user_data_ctx);
		CmdClipboard* pClipboardOut		= CmdClipboard::Create(text);
		pClient->mPendingClipboardOut.Assign(pClipboardOut);
	}
}
#else
static void SetClipboardTextFn_NetImguiImpl(ImGuiContext* ctx, const char* text)
{
	ScopedImguiContext scopedContext(ctx);
	ClientInfo* pClient				= reinterpret_cast<ClientInfo*>(ImGui::GetPlatformIO().Platform_ClipboardUserData);
	CmdClipboard* pClipboardOut		= CmdClipboard::Create(text);
	pClient->mPendingClipboardOut.Assign(pClipboardOut);
}
#endif

//=================================================================================================
// INCOM: INPUT
// Receive new keyboard/mouse/screen resolution input to pass on to dearImgui
//=================================================================================================
void Communications_Incoming_Input(ClientInfo& client)
{
	auto pCmdInput					= static_cast<CmdInput*>(client.mPendingRcv.pCommand);
	if( pCmdInput->mKeyCharCount > ArrayCount(pCmdInput->mKeyChars) ){
		client.mPendingRcv.bError	= true;
		return;
	}
	client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	client.mDesiredFps				= pCmdInput->mDesiredFps > 0.f ? pCmdInput->mDesiredFps : 0.f;
	size_t keyCount(pCmdInput->mKeyCharCount);
	client.mPendingKeyIn.AddData(pCmdInput->mKeyChars, keyCount);
	// Also remember what was pressed, in case this input is replaced before being processed
	uint64_t keyDownMask[IM_ARRAYSIZE(pCmdInput->mInputDownMask)];
	memcpy(keyDownMask, pCmdInput->mInputDownMask, sizeof(keyDownMask));
	const uint64_t mouseDownMask	= pCmdInput->mMouseDownMask;
	client.mPendingInputIn.Assign(pCmdInput);
	// Must be after 'Assign', so the main thread never gets the press of an input more recent than the one it takes
	for(int i(0); i<IM_ARRAYSIZE(keyDownMask); ++i){
		client.mPressedKeyMask[i].fetch_or(keyDownMask[i]);
	}
	client.mPressedMouseMask.fetch_or(mouseDownMask);
}

//=================================================================================================
// INCOM: CLIPBOARD
// Receive server new clipboard content, updating internal cache
//=================================================================================================
void Communications_Incoming_Clipboard(ClientInfo& client)
{
	auto pCmdClipboard				= static_cast<CmdClipboard*>(client.mPendingRcv.pCommand);
	if( !pCmdClipboard->ToPointersChecked() ){
		client.mPendingRcv.bError	= true;
		return;
	}
	client.mPendingRcv.bAutoFree	= false; // Taking ownership of the data
	client.mPendingClipboardIn.Assign(pCmdClipboard);
}

//=================================================================================================
// OUTCOM: TEXTURE
// Transmit the next pending texture command
//=================================================================================================
void Communications_Outgoing_Textures(ClientInfo& client)
{
	// Relaxed load: this is only a cheap 'is there anything queued' test, every
	// actual access to the list is still done under mTextureServerLock below
	if( client.mTextureServerPending.load(std::memory_order_relaxed) )
	{
		std::lock_guard<std::mutex> guard(client.mTextureServerLock);
		CmdTexture* pPendingTexture = client.mTextureServerPending;
		if( pPendingTexture )
		{
			// Get oldest texture command to sent to server
			client.mTextureServerPending	= pPendingTexture->mpNext;
			pPendingTexture->mpNext			= nullptr;
			client.mPendingSend.pCommand	= pPendingTexture;
			client.mPendingSend.bAutoFree	= false; // free handled by main update thread
		}
	}
}

//=================================================================================================
// OUTCOM: BACKGROUND
// Transmit the current client background settings
//=================================================================================================
void Communications_Outgoing_Background(ClientInfo& client)
{
	CmdBackground* pPendingBackground = client.mPendingBackgroundOut.Release();
	if( pPendingBackground )
	{
		client.mPendingSend.pCommand	= pPendingBackground;
		client.mPendingSend.bAutoFree	= true;
	}
}

//=================================================================================================
// OUTCOM: FRAME
// Transmit a new dearImgui frame to render
//=================================================================================================
void Communications_Outgoing_Frame(ClientInfo& client)
{
	CmdDrawFrame* pPendingDraw = client.mPendingFrameOut.Release();
	if( pPendingDraw )
	{
		pPendingDraw->mFrameIndex = client.mFrameIndex++;
		//-----------------------------------------------------------------------------------------
		// Apply delta compression to DrawCommand, when requested
		if( pPendingDraw->mCompressed )
		{
			// Create a new Compressed DrawFrame Command
			if( client.mpCmdDrawLast && !client.mServerCompressionSkip ){
				client.mpCmdDrawLast->ToPointers();
				CmdDrawFrame* pDrawCompressed	= CompressCmdDrawFrame(client.mpCmdDrawLast, pPendingDraw);
				netImguiDeleteSafe(client.mpCmdDrawLast);
				client.mpCmdDrawLast			= pPendingDraw;		// Keep original new command for next frame delta compression
				pPendingDraw					= pDrawCompressed;	// Request compressed copy to be sent to server
			}
			// Save DrawCmd for next frame delta compression
			else {
				pPendingDraw->mCompressed		= false;
				netImguiDeleteSafe(client.mpCmdDrawLast);
				client.mpCmdDrawLast			= pPendingDraw;
			}
		}
		// Server now uses this uncompressed frame as its latest one, so our older copy
		// can no longer be used as a delta base when compression gets re-enabled
		else {
			netImguiDeleteSafe(client.mpCmdDrawLast);
		}
		client.mServerCompressionSkip = false;

		//-----------------------------------------------------------------------------------------
		// Ready to send command to server
		pPendingDraw->ToOffsets();
		client.mPendingSend.pCommand	= pPendingDraw;
		client.mPendingSend.bAutoFree	= client.mpCmdDrawLast != pPendingDraw;
	}
}

//=================================================================================================
// OUTCOM: Clipboard
// Send client 'Copy' clipboard content to Server
//=================================================================================================
void Communications_Outgoing_Clipboard(ClientInfo& client)
{
	CmdClipboard* pPendingClipboard = client.mPendingClipboardOut.Release();
	if( pPendingClipboard ){
		pPendingClipboard->ToOffsets();
		client.mPendingSend.pCommand	= pPendingClipboard;
		client.mPendingSend.bAutoFree	= true;
	}
}

//=================================================================================================
// OUTCOM: Client Name
// Send the client name changed while connected to Server
//=================================================================================================
void Communications_Outgoing_ClientName(ClientInfo& client)
{
	CmdClientName* pPendingClientName = client.mPendingClientNameOut.Release();
	if( pPendingClientName ){
		client.mPendingSend.pCommand	= pPendingClientName;
		client.mPendingSend.bAutoFree	= true;
	}
}

//=================================================================================================
// OUTCOM: Send File
// Send the oldest file waiting to be saved on Server
//=================================================================================================
void Communications_Outgoing_SendFile(ClientInfo& client)
{
	std::lock_guard<std::mutex> guard(client.mSendFileLock);
	if( !client.mSendFilePending.empty() ){
		CmdSendFile* pPendingFile		= client.mSendFilePending.front();
		client.mSendFilePending.erase(client.mSendFilePending.begin());
		pPendingFile->ToOffsets();
		client.mPendingSend.pCommand	= pPendingFile;
		client.mPendingSend.bAutoFree	= true;
	}
}

//=================================================================================================
// INCOMING COMMUNICATIONS
// Returns true when some communication happened, letting the main loop know
// whether it is safe to idle
//=================================================================================================
bool Communications_Incoming(ClientInfo& client)
{
	if( Network::DataReceivePending(client.mpSocketComs) )
	{
		Network::CommandReceive(client.mpSocketComs, client.mPendingRcv, client.mCmdHeaderRcv);

		// Command fully received from Server, process it
		if( client.mPendingRcv.IsDone() )
		{
			if( !client.mPendingRcv.IsError() )
			{
				switch( client.mPendingRcv.pCommand->mType )
				{
					case CmdHeader::eCommands::Input:		Communications_Incoming_Input(client); break;
					case CmdHeader::eCommands::Clipboard:	Communications_Incoming_Clipboard(client); break;
					// Commands not received in main loop, by Client
					case CmdHeader::eCommands::Version:
					case CmdHeader::eCommands::Texture:
					case CmdHeader::eCommands::DrawFrame:
					case CmdHeader::eCommands::Background:
					case CmdHeader::eCommands::ClientName:
					case CmdHeader::eCommands::SendFile:
					case CmdHeader::eCommands::Count: break;
				}
			}

			// Cleanup after read completion
			if( client.mPendingRcv.IsError() ){
				client.ConnectionTerminate(); // Terminate this connection generation (see 'mConnectionEpoch')
			}
			Network::CommandEndPendingCom(client.mPendingRcv);
		}
		return true; // Report activity to the main loop
	}
	return false;
}

//=================================================================================================
// OUTGOING COMMUNICATIONS
// Returns true when some communication happened, letting the main loop know
// whether it is safe to idle
//=================================================================================================
bool Communications_Outgoing(ClientInfo& client)
{
	//---------------------------------------------------------------------------------------------
	// Try finishing sending a pending command to Server
	//---------------------------------------------------------------------------------------------
	bool bComActivity = false; // Report activity to the main loop
	if( client.mPendingSend.IsPending() )
	{
		// Nothing can be sent while the Server isn't reading, which isn't an activity
		const size_t sizeSent	= client.mPendingSend.SizeCurrent;
		Network::DataSend(client.mpSocketComs, client.mPendingSend);
		bComActivity			= client.mPendingSend.IsDone() || client.mPendingSend.SizeCurrent != sizeSent;

		// Free allocated memory for command
		if( client.mPendingSend.IsDone() )
		{
			client.mPendingSend.pCommand->mSent = true;
			if( client.mPendingSend.IsError() ){
				client.ConnectionTerminate(); // Terminate this connection generation (see 'mConnectionEpoch')
			}
			Network::CommandEndPendingCom(client.mPendingSend);
		}
	}
	//---------------------------------------------------------------------------------------------
	// Initiate sending next command to Server, when none are in flight
	// Note: The cmd order is important, textures must always be sent before DrawFrame
	// @sammyfreg todo Could add a frame number awareness to avoid sending only textures with no stop
	//---------------------------------------------------------------------------------------------
	constexpr CmdHeader::eCommands kCommandsOrder[] = {
		CmdHeader::eCommands::Texture, CmdHeader::eCommands::Background,
		CmdHeader::eCommands::Clipboard, CmdHeader::eCommands::ClientName,
		CmdHeader::eCommands::SendFile, CmdHeader::eCommands::DrawFrame};
	constexpr uint32_t kCommandCounts = IM_ARRAYSIZE(kCommandsOrder);

	const bool bWasIdle	= client.mPendingSend.IsIdle();
	uint32_t Index(0);
	while( client.mPendingSend.IsIdle() && Index<kCommandCounts )
	{
		CmdHeader::eCommands NextCmd = kCommandsOrder[Index++];
		switch( NextCmd )
		{
			case CmdHeader::eCommands::Texture:		Communications_Outgoing_Textures(client); break;
			case CmdHeader::eCommands::Background:	Communications_Outgoing_Background(client); break;
			case CmdHeader::eCommands::Clipboard:	Communications_Outgoing_Clipboard(client); break;
			case CmdHeader::eCommands::ClientName:	Communications_Outgoing_ClientName(client); break;
			case CmdHeader::eCommands::SendFile:	Communications_Outgoing_SendFile(client); break;
			case CmdHeader::eCommands::DrawFrame:	Communications_Outgoing_Frame(client); break;
			// Commands not sent in main loop, by Client
			case CmdHeader::eCommands::Input:
			case CmdHeader::eCommands::Version:
			case CmdHeader::eCommands::Count: break;
		}
	}

	// A command was just queued for sending, so there is more work to do right away
	return bComActivity || (bWasIdle && client.mPendingSend.IsPending());
}

//=================================================================================================
// COMMUNICATIONS INITIALIZE
// Initialize a new connection to a RemoteImgui server
//=================================================================================================
bool Communications_Initialize(ClientInfo& client)
{
	CmdVersion cmdVersionSend, cmdVersionRcv;
	PendingCom PendingRcv, PendingSend;

	client.mbComInitActive		= true;
	// Connection generation claimed by the caller with 'ConnectionStart', so a Disconnect() request
	// issued since then is never swallowed by this attempt (see 'mConnectionEpoch')
	uint32_t connectionEpoch	= client.mConnectionEpochActive.load();

	// Disconnect requested before this thread started
	if( client.ConnectionIsTerminated(connectionEpoch) ){
		Network::Disconnect(client.mpSocketPending.exchange(nullptr));
		client.mbComInitActive	= false;
		return false;
	}

	//---------------------------------------------------------------------------------------------
	// Handshake confirming connection validity
	//---------------------------------------------------------------------------------------------
	PendingRcv.pCommand = &cmdVersionRcv;
	// Abort the handshake when the Server goes silent
	const std::chrono::steady_clock::time_point handshakeTimeoutTime	= std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while( !client.ConnectionIsTerminated(connectionEpoch) && Network::CommandReceiveHandshakeStep(client.mpSocketPending, PendingRcv, handshakeTimeoutTime) );

	cmdVersionRcv.mClientName[ArrayCount(cmdVersionRcv.mClientName)-1] = 0; // Never trust the other side to terminate its strings

	bool bForceConnect	= client.mServerForceConnectEnabled && (cmdVersionRcv.mFlags & static_cast<uint8_t>(CmdVersion::eFlags::ConnectForce)) != 0;
	bool bCanConnect	= !PendingRcv.IsError() &&
					!client.ConnectionIsTerminated(connectionEpoch) && // A disconnect was requested while we were handshaking
					cmdVersionRcv.mType		== cmdVersionSend.mType &&
					cmdVersionRcv.mVersion	== cmdVersionSend.mVersion &&
					cmdVersionRcv.mWCharSize	== cmdVersionSend.mWCharSize &&
					(!client.IsConnected() || bForceConnect);

	StringCopy(cmdVersionSend.mClientName, client.mName);
	cmdVersionSend.mFlags			= client.IsConnected() && !bCanConnect ? static_cast<uint8_t>(CmdVersion::eFlags::IsConnected): 0;
	cmdVersionSend.mFlags			|= client.IsConnected() && !client.mServerForceConnectEnabled ? static_cast<uint8_t>(CmdVersion::eFlags::IsUnavailable) : 0;
	cmdVersionSend.mFlags			|= client.mFocusOnConnect ? static_cast<uint8_t>(CmdVersion::eFlags::FocusOnConnect) : 0;

	PendingSend.pCommand	= &cmdVersionSend;
	while( !PendingSend.IsDone() ){
		Network::DataSend(client.mpSocketPending, PendingSend);
	}

	//---------------------------------------------------------------------------------------------
	// Connection established, init client
	//---------------------------------------------------------------------------------------------
	if( bCanConnect && !PendingSend.IsError() && (!client.IsConnected() || bForceConnect) )
	{
		// If we detect an active connection with Server and 'ForceConnect was requested, close it first
		const bool bTakeover = client.IsConnected();
		if( bTakeover ){
			client.ConnectionTerminate(); // Terminate the previous connection generation (see 'mConnectionEpoch')
		}

		// The previous communication thread still releases the commands it was transferring after having
		// cleared its socket, wait for it to be done before reusing them.
		// Note: Only when waiting on Servers, since 'mbClientThreadActive' is about this thread otherwise
		auto isPreviousComActive = [&client](){ return client.IsConnected() || (client.mbListenThreadActive && client.mbClientThreadActive); };
		// Sleep instead of busy-waiting on the communication thread noticing the disconnect
		const std::chrono::steady_clock::time_point disconnectTimeoutTime = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while( isPreviousComActive() && std::chrono::steady_clock::now() < disconnectTimeoutTime ){
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}

		// Give up on this Server if the previous connection refuses to terminate
		bCanConnect = !isPreviousComActive();
		if( bCanConnect && bTakeover ){
			connectionEpoch = client.ConnectionStart(); // This attempt now owns the new connection generation
		}
	}

	if( bCanConnect && !PendingSend.IsError() )
	{
		Network::SocketInfo* pNewComSocket = client.mpSocketPending.exchange(nullptr);
		StringCopy(client.mServerName, cmdVersionRcv.mClientName);
		client.mPendingClientNameOut.Free();									// Handshake already sent the current name
		client.mPendingInputIn.Free();											// Unprocessed input of the previous connection
		for(auto& keyMask : client.mPressedKeyMask){
			keyMask = 0;
		}
		client.mPressedMouseMask			= 0;
		client.mBGSettingSent.mTextureId	= client.mBGSetting.mTextureId-1u;	// Force sending the Background settings (by making different than current settings)
		client.mFrameIndex					= 0;
		client.mClientTextureIDNext			= 0;
		client.mServerForceConnectEnabled	= (cmdVersionRcv.mFlags & static_cast<uint8_t>(CmdVersion::eFlags::ConnectExclusive)) == 0;
		client.mServerFileSizeMaxMB			= cmdVersionRcv.mFileSizeMaxMB;
		client.mPendingRcv					= PendingCom();
		client.mPendingSend					= PendingCom();
		// Must be last, the main thread starts using the values above as soon as it sees a connection
		client.mpSocketComs					= pNewComSocket;					// Take ownerhip of socket
	}

	// Disconnect pending socket if init failed
	Network::SocketInfo* SocketPending	= client.mpSocketPending.exchange(nullptr);
	bool bValidConnection				= SocketPending == nullptr;
	if( SocketPending ){
		NetImgui::Internal::Network::Disconnect(SocketPending);
	}

	client.mbComInitActive = false;
	return bValidConnection;
}

//=================================================================================================
// COMMUNICATIONS DRAIN TEXTURES
// Connection is ending, texture commands not sent yet never will be. Mark them as 'sent' so they
// can be released from our tracking (textures still in use are sent again on next connection,
// see 'ContextOverride').
// Note: 'mTextureServerLock' must be held by the caller
//=================================================================================================
void Communications_DrainTextures(ClientInfo& client)
{
	// Command that was in the middle of being sent
	if( client.mPendingSend.pCommand ){
		client.mPendingSend.pCommand->mSent = true;
	}

	// Commands still waiting for their turn
	CmdTexture* pPendingTexture		= client.mTextureServerPending;
	client.mTextureServerPending	= nullptr;
	while( pPendingTexture )
	{
		CmdTexture* pNextTexture	= pPendingTexture->mpNext;
		pPendingTexture->mpNext		= nullptr;
		pPendingTexture->mSent		= true;
		pPendingTexture				= pNextTexture;
	}
}

//=================================================================================================
// COMMUNICATIONS MAIN LOOP
//=================================================================================================
void Communications_Loop(void* pClientVoid)
{
	IM_ASSERT(pClientVoid != nullptr);
	ClientInfo* pClient				= reinterpret_cast<ClientInfo*>(pClientVoid);
	// Run until the connection generation we were started for is terminated,
	// instead of clearing a shared flag that could swallow a pending Disconnect() request (see 'mConnectionEpoch')
	const uint32_t connectionEpoch	= pClient->mConnectionEpochActive.load();
	pClient->mbClientThreadActive	= true;

	while( !pClient->ConnectionIsTerminated(connectionEpoch) )
	{
		const bool bOutgoingActivity = Communications_Outgoing(*pClient);
		const bool bIncomingActivity = Communications_Incoming(*pClient);

		// Prevent high CPU usage when nothing is left to send or receive.
		// Only reached when both directions are idle, so it never delays a transfer.
		if( !bOutgoingActivity && !bIncomingActivity )
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(kComIdleSleepMs));
		}
	}

	// Socket is cleared under the same lock as the drain, so no texture command can be added in between
	std::unique_lock<std::mutex> textureLock(pClient->mTextureServerLock);
	Communications_DrainTextures(*pClient);
	Network::SocketInfo* pSocket = pClient->mpSocketComs.exchange(nullptr);
	textureLock.unlock();
	if (pSocket){
		NetImgui::Internal::Network::Disconnect(pSocket);
	}
	Network::CommandEndPendingCom(pClient->mPendingSend);	// Command that was in the middle of being sent
	pClient->SendFileClear();								// Socket is cleared, no other file can be added
	pClient->mbClientThreadActive	= false;
}

//=================================================================================================
// COMMUNICATIONS CONNECT THREAD : Reach out and connect to a NetImGuiServer
//=================================================================================================
void CommunicationsConnect(void* pClientVoid)
{
	IM_ASSERT(pClientVoid != nullptr);
	ClientInfo* pClient				= reinterpret_cast<ClientInfo*>(pClientVoid);
	if( Communications_Initialize(*pClient) )
	{
		Communications_Loop(pClientVoid);
	}
	else
	{
		pClient->mbClientThreadActive	= false;
	}
}

//=================================================================================================
// COMMUNICATIONS HOST THREAD : Waiting NetImGuiServer reaching out to us.
//								Launch a new com loop when connection is established
//=================================================================================================
void CommunicationsHost(void* pClientVoid)
{
	ClientInfo* pClient				= reinterpret_cast<ClientInfo*>(pClientVoid);
	pClient->mbListenThreadActive	= true;
	pClient->mpSocketListen			= pClient->mpSocketPending.exchange(nullptr);

	while( pClient->mpSocketListen.load() != nullptr && !pClient->mbDisconnectListen )
	{
		pClient->mpSocketPending = Network::ListenConnect(pClient->mpSocketListen);
		if( pClient->mpSocketPending.load() != nullptr )
		{
			pClient->ConnectionStart();
			if( Communications_Initialize(*pClient) )
			{
				pClient->mbClientThreadActive	= true;	// Set before launching the thread, so it can be waited on
				pClient->mThreadFunction(Client::Communications_Loop, pClient);
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(16));	// Prevents this thread from taking entire core, waiting on server connection requests
	}

	Network::SocketInfo* pSocket	= pClient->mpSocketListen.exchange(nullptr);
	NetImgui::Internal::Network::Disconnect(pSocket);
	pClient->mbListenThreadActive	= false;
}

//=================================================================================================
// Support of the Dear ImGui hooks
// (automatic call to NetImgui::BeginFrame()/EndFrame() on ImGui::BeginFrame()/Imgui::Render()
//=================================================================================================
#if NETIMGUI_IMGUI_CALLBACK_ENABLED
void HookBeginFrame(ImGuiContext*, ImGuiContextHook* hook)
{
	Client::ClientInfo& client = *reinterpret_cast<Client::ClientInfo*>(hook->UserData);
	if (!client.mbInsideNewEnd)
	{
		ScopedBool scopedInside(client.mbInsideHook, true);
		NetImgui::NewFrame(false);
	}
}

void HookEndFrame(ImGuiContext*, ImGuiContextHook* hook)
{
	Client::ClientInfo& client = *reinterpret_cast<Client::ClientInfo*>(hook->UserData);
	if (!client.mbInsideNewEnd)
	{
		ScopedBool scopedInside(client.mbInsideHook, true);
		NetImgui::EndFrame();
	}
}

#endif	// NETIMGUI_IMGUI_CALLBACK_ENABLED

//=================================================================================================
// CLIENT INFO Constructor
//=================================================================================================
ClientInfo::ClientInfo()
: mpSocketPending(nullptr)
, mpSocketComs(nullptr)
, mpSocketListen(nullptr)
, mbClientThreadActive(false)
, mbListenThreadActive(false)
, mbComInitActive(false)
{
}

//=================================================================================================
// CLIENT INFO Destructor
//=================================================================================================
ClientInfo::~ClientInfo()
{
	ContextRemoveHooks();

	// Free all tracked textures
	for(auto cmdTexture : mTextureCmdTracked){
		netImguiDelete(cmdTexture);
	}
	mTextureCmdTracked.clear();

	netImguiDeleteSafe(mpCmdInputPending);
	netImguiDeleteSafe(mpCmdDrawLast);
	netImguiDeleteSafe(mpCmdClipboard);
	SendFileClear();
}

//=================================================================================================
// Add a file to the list waiting to be sent to the Server, taking ownership of it.
// Returns false (and deletes it) when not connected, refused by this Server or too many are already waiting.
// Note: Connection is tested under the lock, so a file is never sent to the next Server connected
//=================================================================================================
bool ClientInfo::SendFileAdd(CmdSendFile* pCmdSendFile)
{
	constexpr int kPendingMax = 16;
	std::lock_guard<std::mutex> guard(mSendFileLock);
	if( !IsConnected() || !IsFileSizeAccepted(pCmdSendFile->mFileSize) || mSendFilePending.Size >= kPendingMax ){
		netImguiDelete(pCmdSendFile);
		return false;
	}
	mSendFilePending.push_back(pCmdSendFile);
	return true;
}

//=================================================================================================
// Discard the files not sent yet
//=================================================================================================
void ClientInfo::SendFileClear()
{
	std::lock_guard<std::mutex> guard(mSendFileLock);
	for(CmdSendFile* pCmdSendFile : mSendFilePending){
		netImguiDelete(pCmdSendFile);
	}
	mSendFilePending.clear();
}

//=================================================================================================
// Initialize the associated ImguiContext
//=================================================================================================
void ClientInfo::ContextInitialize()
{
	mpContext				= ImGui::GetCurrentContext();
#if NETIMGUI_IMGUI_CALLBACK_ENABLED
	ImGuiContextHook hookNewframe, hookEndframe;
	ContextRemoveHooks();
	hookNewframe.HookId		= 0;
	hookNewframe.Type		= ImGuiContextHookType_NewFramePre;
	hookNewframe.Callback	= HookBeginFrame;
	hookNewframe.UserData	= this;
	mhImguiHookNewframe		= ImGui::AddContextHook(mpContext, &hookNewframe);
	hookEndframe.HookId		= 0;
	hookEndframe.Type		= ImGuiContextHookType_RenderPost;
	hookEndframe.Callback	= HookEndFrame;
	hookEndframe.UserData	= this;
	mhImguiHookEndframe		= ImGui::AddContextHook(mpContext, &hookEndframe);
#endif
#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
	mbOldFontUploaded		= false;
#endif
}

//=================================================================================================
// Take over a Dear ImGui context for use with NetImgui
//=================================================================================================
void ClientInfo::ContextOverride()
{
	ScopedImguiContext scopedSourceCtx(mpContext);

	// Fetched before sending anything, so a connection replaced while in this function is detected on next frame
	mContextOverrideEpoch = mConnectionEpochActive;

	// Server wheel totals restart with each connection, and the last input of the previous one must not be applied again.
	// Key and button states are kept, to release the ones that were held when disconnecting.
	netImguiDeleteSafe(mpCmdInputPending);
	mPreviousInputState.mMouseWheelVertPrev		= 0.f;
	mPreviousInputState.mMouseWheelHorizPrev	= 0.f;

	// Keep a copy of original settings of this context
	mSavedContextValues.Save(mpContext);
	mLastOutgoingDrawCheckTime = std::chrono::steady_clock::now();

	// Override some settings
	// Note: Make sure every setting overwritten here, are handled in 'SavedImguiContext::Save(...)'
	{
		ImGuiIO& newIO				= ImGui::GetIO();
		newIO.MouseDrawCursor		= false;
		newIO.BackendPlatformName	= "NetImgui";
		newIO.BackendRendererName	= "DirectX11";
#if NETIMGUI_HAS_VIEWPORT_DPI
		newIO.ConfigDpiScaleFonts	= false; // DPI adjustements handled by Server
#endif
#if IMGUI_VERSION_NUM < 18700
		for (uint32_t i(0); i < ImGuiKey_COUNT; ++i) {
			newIO.KeyMap[i] = i;
		}
#endif
#if IMGUI_VERSION_NUM < 19110
		newIO.GetClipboardTextFn				= GetClipboardTextFn_NetImguiImpl;
		newIO.SetClipboardTextFn				= SetClipboardTextFn_NetImguiImpl;
		newIO.ClipboardUserData					= this;
#else
		ImGuiPlatformIO& platformIO				= ImGui::GetPlatformIO();
		platformIO.Platform_GetClipboardTextFn	= GetClipboardTextFn_NetImguiImpl;
		platformIO.Platform_SetClipboardTextFn	= SetClipboardTextFn_NetImguiImpl;
		platformIO.Platform_ClipboardUserData	= this;
#endif
#if defined(IMGUI_HAS_VIEWPORT)
		newIO.ConfigFlags						&= ~(ImGuiConfigFlags_ViewportsEnable); // Viewport unsupported at the moment
#endif

		// Resend every tracked textures
		// Note: 'mSent' is only false when already waiting to be sent on this new connection
		for(auto textureCmd : mTextureCmdTracked ){
			if( textureCmd->mStatus == CmdTexture::eType::Create && !textureCmd->mCanDeleteCmd && textureCmd->mSent ){
				TextureCmdServerAdd(*textureCmd);
			}
		}

#if NETIMGUI_IMGUI_TEXTURES_ENABLED
		mFontSavedScaling				= ImGui::GetStyle().FontScaleDpi;
		// Dear ImGui does not allow switching to managed textures after a legacy atlas build.
		// NetImgui can still send the retained atlas pixels without changing the renderer flag.
		const ImFontAtlas* pFontAtlas	= newIO.Fonts;
		const bool bLegacyAtlasBuilt	= pFontAtlas && pFontAtlas->TexIsBuilt && !pFontAtlas->RendererHasTextures;
		if( !bLegacyAtlasBuilt )
		{
			newIO.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		}
		ManagedTextureUpdate(true); // Force resend all Dear Imgui managed textures
#else
		if( mOldFontCreationFunction != nullptr )
		{
			newIO.FontGlobalScale		= 1;
			mFontServerScale			= -1.f;
			mOldFontDPIScalingLastCheck	= -1.f;
		}
#endif
	}
}

//=================================================================================================
// Restore a Dear ImGui context to initial state before we modified it
//=================================================================================================
void ClientInfo::ContextRestore()
{
	// Note: only happens if context overriden is same as current one, to prevent trying to restore to a deleted context
	if (IsContextOverriden() && ImGui::GetCurrentContext() == mpContext)
	{
#ifdef IMGUI_HAS_VIEWPORT
		// Prevents issue with mismatched frame tracking, when restoring enabled viewport feature (unless the application already did it this frame)
		if (mpContext->FrameCountPlatformEnded < mpContext->FrameCount)
			ImGui::UpdatePlatformWindows();
#endif
#if NETIMGUI_IMGUI_TEXTURES_ENABLED
		ImGui::GetStyle().FontScaleDpi = mFontSavedScaling;
#else
		if( mOldFontCreationFunction && ImGui::GetIO().Fonts && ImGui::GetIO().Fonts->Fonts.size() > 0)
		{
			float noScaleSize	= ImGui::GetIO().Fonts->Fonts[0]->FontSize / mFontServerScale;
			float originalScale = mSavedContextValues.mOldFontGeneratedSize / noScaleSize;
			mOldFontCreationFunction(mFontSavedScaling, originalScale);
		}
#endif
		mSavedContextValues.Restore(mpContext);
	}
}

//=================================================================================================
// Remove callback hooks, once we detect a disconnection
//=================================================================================================
void ClientInfo::ContextRemoveHooks()
{
#if NETIMGUI_IMGUI_CALLBACK_ENABLED
	if (mpContext && mhImguiHookNewframe != 0)
	{
		ImGui::RemoveContextHook(mpContext, mhImguiHookNewframe);
		ImGui::RemoveContextHook(mpContext, mhImguiHookEndframe);
		mhImguiHookNewframe = mhImguiHookEndframe = 0;
	}
#endif
}

//=================================================================================================
// If backend doesn't support Dear ImGui managed texture (used by font) as indicated with
// 'ImGuiBackendFlags_RendererHasTextures', we still want to handle it with our RemoteServer
// so we take it upon ourselves to clear the list of texture updates.
// Otherwise, we'd be constantly re applying the same updates
//=================================================================================================
void ClientInfo::ManagedTextureClear()
{
#if NETIMGUI_IMGUI_TEXTURES_ENABLED
	if( IsConnected() && (mSavedContextValues.mBackendFlags & ImGuiBackendFlags_RendererHasTextures) == 0)
	{
		// This is basically a stripped version of 'ImGui_ImplDX11_UpdateTexture'
		// where we only care about the TexID and status values
		ImVector<ImTextureData*>& Textures = ImGui::GetPlatformIO().Textures;
		for(auto TexData : Textures)
		{
			if (TexData->Status == ImTextureStatus_WantCreate )
			{
				IM_ASSERT(TexData->TexID == ImTextureID_Invalid && TexData->BackendUserData == nullptr);
				static ImTextureID sUniqueID(1);
				TexData->SetTexID(static_cast<ImTextureID>(sUniqueID++));
				TexData->SetStatus(ImTextureStatus_OK);
			}
			else if (TexData->Status == ImTextureStatus_WantUpdates)
			{
				TexData->SetStatus(ImTextureStatus_OK);
			}
			else if (TexData->Status == ImTextureStatus_WantDestroy && TexData->UnusedFrames > 0)
			{
				TexData->SetTexID(ImTextureID_Invalid);
				TexData->SetStatus(ImTextureStatus_Destroyed);
			}
		}
	}
#endif
}

//=================================================================================================
// Process backend texture updates and forward it to NetImguiServer
// Note: This is mostly used by the Font Atlas Texture added in Dear ImGui 1.92+
//=================================================================================================
void ClientInfo::ManagedTextureUpdate(bool bResendAll)
{
#if NETIMGUI_IMGUI_TEXTURES_ENABLED
	if( IsConnected() )
	{
		ImVector<ImTextureData*>& Textures	= ImGui::GetPlatformIO().Textures;
		ImTextureRef ClientTextureRef;

		// We know we are starting fresh, clear old tracking info
		if (bResendAll)
		{
			mTexturesManagedList.clear();
		}

		//-----------------------------------------------------------------------------------------
		// Find and send all Dear ImGui managed textures creation/update to
		// remote NetImgui Server
		//-----------------------------------------------------------------------------------------
		for(auto TexData : Textures)
		{
			ClientTextureRef._TexData	= TexData;
			ImTextureStatus TexStatus	= TexData != nullptr ? TexData->Status : ImTextureStatus_OK;
			eTexFormat TexFormat		= NetImgui::Internal::ConvertTextureFormat(TexData->Format);
			uint32_t dataSize			= 0;
			uint16_t w					= static_cast<uint16_t>(TexData->Width);
			uint16_t h					= static_cast<uint16_t>(TexData->Height);

			if( (TexStatus == ImTextureStatus_WantCreate) ||
				(bResendAll && TexStatus != ImTextureStatus_Destroyed && TexStatus != ImTextureStatus_WantDestroy))
			{
				TexData->UniqueID			= (int)++mClientTextureIDNext;
				ClientTextureID clientTexID	= ConvertToClientTexID(ClientTextureRef);
				CmdTexture* pCmdTexture		= TextureCmdAllocate(clientTexID, w, h, TexFormat, dataSize);
				if( pCmdTexture )
				{
					memcpy(pCmdTexture->mpTextureData.Get(), TexData->GetPixels(), dataSize);
					pCmdTexture->mUpdatable		= true;	// No good way of knowing this, so for now set all Dear ImGuiManaged texture as 'updatable'
					pCmdTexture->mCanDeleteCmd	= true;	// Let Dear ImGui keep track of these textures, no need to keep the cmd alive
					TextureCmdAdd(*pCmdTexture);
				}
			}
			else if( TexStatus == ImTextureStatus_WantUpdates )
			{
				uint16_t dstW			= static_cast<uint16_t>(TexData->UpdateRect.w);
				uint16_t dstH			= static_cast<uint16_t>(TexData->UpdateRect.h);
				CmdTexture* pCmdTexture	= TextureCmdAllocate(ConvertToClientTexID(ClientTextureRef), dstW, dstH, TexFormat, dataSize);
				if( pCmdTexture )
				{
					size_t SrcLineBytes		= static_cast<size_t>(TexData->GetPitch());
					size_t DstLineBytes		= static_cast<size_t>(TexData->BytesPerPixel*TexData->UpdateRect.w);
					size_t OffsetBytes		= static_cast<size_t>(TexData->GetPitch()*TexData->UpdateRect.y + TexData->BytesPerPixel*TexData->UpdateRect.x);
					const uint8_t* pDataSrc = reinterpret_cast<uint8_t*>(TexData->GetPixels());
					uint8_t* pDataDst		= pCmdTexture->mpTextureData.Get();
					for(uint64_t y(0); y < TexData->UpdateRect.h; ++y)
					{
						memcpy(	&pDataDst[y*DstLineBytes],
								&pDataSrc[OffsetBytes+(y*SrcLineBytes)],
								DstLineBytes);
					}
					pCmdTexture->mStatus		= CmdTexture::eType::Update;
					pCmdTexture->mOffsetX		= TexData->UpdateRect.x;
					pCmdTexture->mOffsetY		= TexData->UpdateRect.y;
					pCmdTexture->mUpdatable		= true;
					pCmdTexture->mCanDeleteCmd	= true;
					TextureCmdAdd(*pCmdTexture);
				}
			}
		}

		//-----------------------------------------------------------------------------------------
		// Detects Textures removal that have not been tracked
		// (caused by internal font atlas changes)
		// Not ideal with large texture count but should be ok for most cases.
		//-----------------------------------------------------------------------------------------
		// First quick lookup detecting if something changed in texture list
		bool bChanged = mTexturesManagedList.Size != Textures.Size;
		for (int i(0); i < mTexturesManagedList.Size && !bChanged; ++i)
		{
			ClientTextureRef._TexData	= Textures[i];
			bChanged					= (mTexturesManagedList[i] != ConvertToClientTexID(ClientTextureRef));
		}

		// If it did, do more expensive lookup of removed textures
		if( bChanged )
		{
			for(int i(0); i<mTexturesManagedList.Size; ++i)
			{
				bool bFound(false);
				for(int j(0); !bFound && j<Textures.Size; ++j)
				{
					ClientTextureRef._TexData	= Textures[j];
					bFound						= (mTexturesManagedList[i] == ConvertToClientTexID(ClientTextureRef));
				}

				// Remove textures no longuer in Dear ImGui managed textures
				if( !bFound )
				{
					TextureDestroyCmdAdd(mTexturesManagedList[i]);
				}
			}
			// Update our list of Dear ImGui managed textures
			mTexturesManagedList.resize(Textures.Size);
			for (int i(0); i < Textures.Size; ++i)
			{
				ClientTextureRef._TexData	= Textures[i];
				mTexturesManagedList[i]		= ConvertToClientTexID(ClientTextureRef);
			}
		}
	}
#endif

	TextureCmdRelease();
}

//=================================================================================================
// As soon as we detect a command to be un-needed, release it
// Note:User created TextureCommand are kept alive since they are not
//		tracked by Dear ImGui and could be needed for resend later
//=================================================================================================
void ClientInfo::TextureCmdRelease()
{
	if( mbTextureCmdUpdated )
	{
		mbTextureCmdUpdated = false;
		for(int i(0); i<mTextureCmdTracked.Size; ++i)
		{
			if( mTextureCmdTracked[i]->mCanDeleteCmd )
			{
				if( mTextureCmdTracked[i]->mSent )
				{
					// Erase swap with last element and process new item moved to same index
					netImguiDelete(mTextureCmdTracked[i]);
					mTextureCmdTracked[i] = mTextureCmdTracked[mTextureCmdTracked.Size-1];
					mTextureCmdTracked.resize(mTextureCmdTracked.Size-1);
					--i;
				}
				else
				{
					mbTextureCmdUpdated = true;
				}
			}
		}
	}
}

// Allocate a new Texture Command and fill-in it's data
CmdTexture* ClientInfo::TextureCmdAllocate(ClientTextureID clientTexID, uint16_t width, uint16_t height, eTexFormat format, uint32_t& dataSizeInOut)
{
	bool IsValid = format != eTexFormat::kTexFmt_Invalid && width != 0 && height != 0;
	if( format < eTexFormat::kTexFmtCustom && IsValid){
		dataSizeInOut = GetTexture_BytePerImage(format, width, height);
	}

	uint32_t SizeNeeded		= IsValid ? dataSizeInOut + sizeof(CmdTexture) : sizeof(CmdTexture);
	CmdTexture* pCmdTexture	= netImguiSizedNew<CmdTexture>(SizeNeeded);
	if( pCmdTexture )
	{
		pCmdTexture->mpTextureData.SetPtr(reinterpret_cast<uint8_t*>(&pCmdTexture[1]));
		pCmdTexture->mStatus			= IsValid ? CmdTexture::eType::Create : CmdTexture::eType::Destroy;
		pCmdTexture->mSize				= SizeNeeded;
		pCmdTexture->mWidth				= width;
		pCmdTexture->mHeight			= height;
		pCmdTexture->mTextureClientID	= clientTexID;
		pCmdTexture->mFormat			= static_cast<uint8_t>(format);
		pCmdTexture->mUpdatable			= false;
		pCmdTexture->mCanDeleteCmd		= !IsValid;	// Destroy commands are never needed again once sent
	}
	return pCmdTexture;
}

// Start tracking this client texture
// Note: Command might already be released when this returns, do not use it afterward
void ClientInfo::TextureCmdAdd(CmdTexture& cmdTexture)
{
	// Find entries with same ID, so we can let system know it is safe to delete it
	for(int i(0); i<mTextureCmdTracked.Size; ++i)
	{
		CmdTexture* pCmdTexture = mTextureCmdTracked[i];
		if( pCmdTexture && pCmdTexture->mTextureClientID == cmdTexture.mTextureClientID )
		{
			pCmdTexture->mCanDeleteCmd = true;
		}
	}

	TextureCmdServerAdd(cmdTexture);			// Request texture to be sent over to Server
	mTextureCmdTracked.push_back(&cmdTexture);	// Add the new entry needing to be tracked
	mbTextureCmdUpdated = true;					// Let the system know there's been some changes
	TextureCmdRelease();						// Not only done in 'EndFrame', since it might not be called while disconnected
}

// Helper method to create an add TextureCmd to destroy requested ClientTexID
void ClientInfo::TextureDestroyCmdAdd(ClientTextureID clientTexID)
{
	uint32_t Unused(0);
	CmdTexture* pTextureCmd = TextureCmdAllocate(clientTexID, 0, 0, eTexFormat::kTexFmt_Invalid, Unused);
	if( pTextureCmd )
	{
		TextureCmdAdd(*pTextureCmd);
	}
}

//=================================================================================================
// Add a texture command to the pending server texture list
//=================================================================================================
void ClientInfo::TextureCmdServerAdd(CmdTexture& cmdTexture)
{
	if( cmdTexture.mpTextureData.IsPointer() )
	{
		cmdTexture.mpTextureData.ToOffset();
	}

	// Connection status must be tested under the lock, the list is emptied when connection ends
	std::lock_guard<std::mutex> guard(mTextureServerLock);
	if( IsConnected() )
	{
		// Find last added entry and remove all unprocessed texture commands with same id
		// (only need latest create/destroy action but can have multiple update queued)
		// List walked through a local head, then published back to the atomic member
		CmdTexture* pPendingHead  = mTextureServerPending;
		CmdTexture** ppTexNextPtr = &pPendingHead;
		while( (*ppTexNextPtr) != nullptr )
		{
			if(	cmdTexture.mStatus != CmdTexture::eType::Update &&
				cmdTexture.mSent == false &&
				cmdTexture.mTextureClientID == (*ppTexNextPtr)->mTextureClientID )
			{
				// Mark as 'sent' so it can be relased from our tracking
				CmdTexture* pTextNextNext	= (*ppTexNextPtr)->mpNext;
				(*ppTexNextPtr)->mSent		= true;
				(*ppTexNextPtr)->mpNext		= nullptr;
				(*ppTexNextPtr)				= pTextNextNext;
				continue;
			}
			ppTexNextPtr	= &((*ppTexNextPtr)->mpNext);
		}

		// Add as last element and ready to be sent
		cmdTexture.mSent	= false;
		cmdTexture.mpNext	= nullptr;
		*ppTexNextPtr		= &cmdTexture;
		mTextureServerPending = pPendingHead; // Publish the updated list head
	}
	// Nothing to wait for, command can be released as soon as it is un-needed
	else
	{
		cmdTexture.mSent	= true;
	}
}

//=================================================================================================
// Create a new Draw Command from Dear Imgui draw data.
// 1. New ImGui frame has been completed, create a new draw command from draw data (Main Thread)
// 2. We see a pending Draw Command, take ownership of it and send it to Server (Com thread)
//=================================================================================================
void ClientInfo::ProcessDrawData(const ImDrawData* pDearImguiData, ImGuiMouseCursor mouseCursor)
{
	if( !mbValidDrawFrame )
		return;

	CmdDrawFrame* pDrawFrameNew = ConvertToCmdDrawFrame(pDearImguiData, mouseCursor);
	pDrawFrameNew->mCompressed	= mClientCompressionMode == eCompressionMode::kForceEnable || (mClientCompressionMode == eCompressionMode::kUseServerSetting && mServerCompressionEnabled);
	mPendingFrameOut.Assign(pDrawFrameNew);
}

#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
//=================================================================================================
// Detect when the Font Atlas as been modified by user (to know when to resend it)
//=================================================================================================
bool ClientInfo::OldFontIsChanged() const
{
	bool bChanged(false);
	const ImFontAtlas* pFonts = ImGui::GetIO().Fonts;
	if( pFonts )
	{
		bChanged		= (mOldFontSizes.Size != pFonts->Fonts.Size) ||
					(mOldFontGlyphCount.Size != pFonts->Fonts.Size) ||
					(mOldFontTextureID != ConvertToClientTexID(pFonts->TexID));

		for(int i(0); i<mOldFontSizes.Size && !bChanged; ++i)
		{
			bChanged |= mOldFontSizes[i]		!= pFonts->Fonts[i]->FontSize;
			bChanged |= mOldFontGlyphCount[i]	!= pFonts->Fonts[i]->Glyphs.Size;
		}
	}
	return bChanged;
}

//=================================================================================================
// Update font atlas change tracking
//=================================================================================================
void ClientInfo::OldFontUpdate()
{
	const ImFontAtlas* pFonts = ImGui::GetIO().Fonts;
	if( pFonts )
	{
		mbOldFontUploaded	= true;
		mOldFontTextureID	= ConvertToClientTexID(pFonts->TexID);
		mOldFontSizes.resize(pFonts->Fonts.Size, 0.f);
		mOldFontGlyphCount.resize(pFonts->Fonts.Size, 0);
		for(int i(0); i<mOldFontSizes.Size; ++i)
		{
			mOldFontSizes[i]		= pFonts->Fonts[i]->FontSize;
			mOldFontGlyphCount[i]	= pFonts->Fonts[i]->Glyphs.Size;
		}
	}
}
#endif // !NETIMGUI_IMGUI_TEXTURES_ENABLED

}}} // namespace NetImgui::Internal::Client

#include "NetImgui_WarningReenable.h"
#endif //#if NETIMGUI_ENABLED
