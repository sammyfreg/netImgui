#include "NetImgui_Shared.h"
#include "NetImgui_WarningDisable.h"

#if NETIMGUI_ENABLED
#include <algorithm>
#include <chrono>
#include <thread>
#include "NetImgui_Client.h"
#include "NetImgui_Network.h"
#include "NetImgui_CmdPackets.h"

using namespace NetImgui::Internal;

namespace NetImgui {

static Client::ClientInfo* gpClientInfo = nullptr;

bool ProcessInputData(Client::ClientInfo& client);

static constexpr std::chrono::milliseconds kWaitSleepDuration(1);
static constexpr std::chrono::seconds kWaitTimeoutDuration(5);

//=================================================================================================
// Wait for the communication threads to finish, without burning a core.
// Returns false when the threads are still active after the timeout.
//=================================================================================================
static bool WaitForClientInactive(Client::ClientInfo& client)
{
	const std::chrono::steady_clock::time_point timeoutTime = std::chrono::steady_clock::now() + kWaitTimeoutDuration;
	while( client.IsActive() ){
		if( std::chrono::steady_clock::now() >= timeoutTime ){
			return false;
		}
		std::this_thread::sleep_for(kWaitSleepDuration);
	}
	return true;
}

//=================================================================================================
// Put back the local settings that 'NewFrame' replaced with the server ones
//=================================================================================================
static void RestoreFrameSettings(const Client::ClientInfo& client)
{
#if NETIMGUI_IMGUI_TEXTURES_ENABLED
	ImGui::GetStyle().FontScaleDpi	= client.mFontSavedScaling;
#endif
	ImGui::GetIO().DisplaySize		= client.mSavedDisplaySize;
}

//=================================================================================================
// Give the context back to the program, once disconnected.
// Can be called while drawing (from a 'Disconnect' button for example), when the context must be left
// untouched for the frame to complete normally. The next 'NewFrame' takes care of it instead.
//=================================================================================================
static void ReleaseContext(Client::ClientInfo& client)
{
	if( !client.mbIsDrawing )
	{
		client.ContextRestore();
		client.ContextRemoveHooks();
	}
}

//=================================================================================================
void DefaultStartCommunicationThread(void ComFunctPtr(void*), void* pClient)
//=================================================================================================
{
// Visual Studio 2017 generate this warning on std::thread, avoid the warning preventing build
#if defined(_MSC_VER) && (_MSC_VER < 1920)
	#pragma warning	(push)
	#pragma warning (disable: 4625)		// 'std::_LaunchPad<_Target>' : copy constructor was implicitly defined as deleted
	#pragma warning (disable: 4626)		// 'std::_LaunchPad<_Target>' : assignment operator was implicitly defined as deleted
#endif

	std::thread(ComFunctPtr, pClient).detach();

#if defined(_MSC_VER) && (_MSC_VER < 1920)
	#pragma warning	(pop)
#endif
}

//=================================================================================================
// Setup shared by 'ConnectToApp' and 'ConnectFromApp', before opening their socket.
// Returns null when no new connection can be started.
//=================================================================================================
static Client::ClientInfo* PrepareConnection(const char* clientName, FontCreateFuncPtr fontCreateFunction)
{
	if (!gpClientInfo) return nullptr;

	Client::ClientInfo& client	= *gpClientInfo;
	Disconnect();

	// Abort when the previous connection refuses to terminate
	if( !WaitForClientInactive(client) ){
		return nullptr;
	}

	ReleaseContext(client);

	StringCopy(client.mName, (clientName == nullptr || clientName[0] == 0 ? "Unnamed" : clientName));
#if NETIMGUI_IMGUI_TEXTURES_ENABLED
	IM_UNUSED(fontCreateFunction);
#else
	client.mOldFontCreationFunction	= fontCreateFunction;
#endif
	return &client;
}

//=================================================================================================
bool ConnectToApp(const char* clientName, const char* ServerHost, uint32_t serverPort, ThreadFunctPtr threadFunction, FontCreateFuncPtr FontCreateFunction)
//=================================================================================================
{
	Client::ClientInfo* pClient		= PrepareConnection(clientName, FontCreateFunction);
	if (!pClient) return false;

	Client::ClientInfo& client		= *pClient;
	client.mpSocketPending			= Network::Connect(ServerHost, serverPort);
	const bool bStarted				= client.mpSocketPending.load() != nullptr;
	if (bStarted)
	{
		client.ContextInitialize();
		threadFunction = threadFunction == nullptr ? DefaultStartCommunicationThread : threadFunction;
		// Set before launching the thread, so a 'Disconnect' or 'Shutdown' issued before it runs
		// still terminates this attempt and waits for it
		client.ConnectionStart();
		client.mbClientThreadActive	= true;
		threadFunction(Client::CommunicationsConnect, &client);
	}

	return bStarted;
}

//=================================================================================================
bool ConnectFromApp(const char* clientName, uint32_t clientPort, ThreadFunctPtr threadFunction, FontCreateFuncPtr FontCreateFunction)
//=================================================================================================
{
	Client::ClientInfo* pClient		= PrepareConnection(clientName, FontCreateFunction);
	if (!pClient) return false;

	Client::ClientInfo& client		= *pClient;

	// Use the first port available, starting with the requested one
	constexpr uint32_t kPortMax		= 0xFFFF;
	Network::SocketInfo* pListen	= Network::ListenStart(clientPort);
	for(uint32_t i(1); pListen == nullptr && i <= client.mClientPortRetry && clientPort + i <= kPortMax; ++i){
		pListen						= Network::ListenStart(clientPort + i);
	}
	client.mpSocketPending			= pListen;
	client.mThreadFunction			= (threadFunction == nullptr) ? DefaultStartCommunicationThread : threadFunction;
	const bool bStarted				= client.mpSocketPending.load() != nullptr;
	if (bStarted)
	{
		client.ContextInitialize();
		// Set before launching the thread, so a 'Disconnect' or 'Shutdown' issued before it runs
		// still terminates it and waits for it
		client.mbDisconnectListen	= false;
		client.mbListenThreadActive	= true;
		client.mThreadFunction(Client::CommunicationsHost, &client);
	}

	return bStarted;
}

//=================================================================================================
void Disconnect(void)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client	= *gpClientInfo;
	client.mbDisconnectListen	= true;
	client.ConnectionTerminate();

	// Wait on 'listening'host' thread to terminate.
	// Listening sockets are non-blocking so the host thread can abort

	const std::chrono::steady_clock::time_point timeoutTime = std::chrono::steady_clock::now() + kWaitTimeoutDuration;
	while( (client.mbComInitActive || client.IsActive()) && std::chrono::steady_clock::now() < timeoutTime ){
		std::this_thread::sleep_for(kWaitSleepDuration);
	}

	Network::SocketInfo* pPendingSocket = client.mpSocketPending.exchange(nullptr);
	if( pPendingSocket ){
		Network::Disconnect(pPendingSocket);
	}

	ReleaseContext(client);
}

//=================================================================================================
bool IsConnected(void)
//=================================================================================================
{
	if (!gpClientInfo) return false;

	Client::ClientInfo& client = *gpClientInfo;

	// If disconnected in middle of a remote frame drawing,
	// want to behave like it is still connected to finish frame properly
	return client.IsConnected() || IsDrawingRemote();
}

//=================================================================================================
bool IsConnectionPending(void)
//=================================================================================================
{
	if (!gpClientInfo) return false;

	Client::ClientInfo& client = *gpClientInfo;
	return client.IsConnectPending();
}

//=================================================================================================
bool IsDrawing(void)
//=================================================================================================
{
	if (!gpClientInfo) return false;

	Client::ClientInfo& client = *gpClientInfo;
	return client.mbIsDrawing;
}

//=================================================================================================
bool IsDrawingRemote(void)
//=================================================================================================
{
	if (!gpClientInfo) return false;

	Client::ClientInfo& client = *gpClientInfo;
	return IsDrawing() && client.mbIsRemoteDrawing;
}

//=================================================================================================
bool NewFrame(bool bSupportFrameSkip)
//=================================================================================================
{
	if (!gpClientInfo || gpClientInfo->mbIsDrawing) return false;

	Client::ClientInfo& client = *gpClientInfo;
	ScopedBool scopedInside(client.mbInsideNewEnd, true);

	// ImGui Newframe handled by remote connection settings
	if( NetImgui::IsConnected() )
	{
		ImGui::SetCurrentContext(client.mpContext);

		// Connection was replaced by a new one since last frame, without us ever seeing the disconnect.
		// Start over, since the new server hasn't received any of our textures
		if( client.IsContextOverriden() && client.mContextOverrideEpoch != client.mConnectionEpochActive ){
			client.ContextRestore();
		}

		// Save current context settings and override settings to fit our netImgui usage
		if (!client.IsContextOverriden() ){
			client.ContextOverride();
		}

		auto elapsedCheck					= std::chrono::steady_clock::now() - client.mLastOutgoingDrawCheckTime;
		auto elapsedDraw					= std::chrono::steady_clock::now() - client.mLastOutgoingDrawTime;
		auto elapsedCheckMs					= static_cast<float>(std::chrono::duration_cast<std::chrono::microseconds>(elapsedCheck).count()) / 1000.f;
		auto elapsedDrawMs					= static_cast<float>(std::chrono::duration_cast<std::chrono::microseconds>(elapsedDraw).count()) / 1000.f;
		client.mLastOutgoingDrawCheckTime	= std::chrono::steady_clock::now();

		// Update input and see if remote netImgui expect a new frame.
		// Also backup the local settings that will be overriden
		client.mbValidDrawFrame				= false;
		client.mSavedDisplaySize			= ImGui::GetIO().DisplaySize;
	#if NETIMGUI_IMGUI_TEXTURES_ENABLED
		client.mFontSavedScaling			= ImGui::GetStyle().FontScaleDpi;
	#endif
		// Take into account delay until next method call, for more precise fps
		if( client.mDesiredFps > 0.f && (elapsedDrawMs + elapsedCheckMs/2.f) > (1000.f/client.mDesiredFps) )
		{
			client.mLastOutgoingDrawTime	= std::chrono::steady_clock::now();
			client.mbValidDrawFrame			= true;
		#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
			// We are about to start drawing for remote context, check for font data update
			if( client.OldFontIsChanged() )
			{
				uint8_t* pPixelData(nullptr); int width(0), height(0);
				ImGui::GetIO().Fonts->GetTexDataAsAlpha8(&pPixelData, &width, &height);
				SendDataTexture(ImGui::GetIO().Fonts->TexID, pPixelData, static_cast<uint16_t>(width), static_cast<uint16_t>(height), eTexFormat::kTexFmtA8);
			}
			// No font texture has been sent to the netImgui server, you can either
			// 1. Leave font data available in ImGui (not call ImGui::ClearTexData) for netImgui to auto send it
			// 2. Manually call 'NetImgui::SendDataTexture' with font texture data
			assert(client.mbOldFontUploaded);
		#endif
		}
		ProcessInputData(client);

		// Always apply the Server provided DPI scaling on every remote frame, otherwise
		// the layout alternates between local and remote scaling, causing hit test issues.
	#if NETIMGUI_IMGUI_TEXTURES_ENABLED
		ImGui::GetStyle().FontScaleDpi	= client.mFontServerScale;
	#endif

		// Update current active content with our time
		ImGui::GetIO().DeltaTime = std::max<float>(1.f / 1000.f, elapsedCheckMs/1000.f);

		// NetImgui isn't waiting for a new frame, try to skip drawing when caller supports it
		if( !client.mbValidDrawFrame && bSupportFrameSkip )
		{
			// No 'EndFrame' will follow, restore the local settings now. Otherwise the next frame
			// saves the server ones as local settings
			RestoreFrameSettings(client);
			return false;
		}
	}
	// Regular Imgui NewFrame
	else
	{
		// Restore context setting override, after a disconnect
		client.ContextRestore();
	}

	// A new frame is expected, update the current time of the drawing context, and let Imgui know to prepare a new drawing frame
	client.mbIsRemoteDrawing	= NetImgui::IsConnected();
	client.mbIsDrawing			= true;

	// Reset Dear ImGui managed Textures status if not handled by backend, to not re-process the same elements (active on 1.92+)
	client.ManagedTextureClear();

	// This function can be called from a 'NewFrame' ImGui hook, we should not start a new frame again
	if (!client.mbInsideHook)
	{
		ImGui::NewFrame();
	}

	return true;
}

//=================================================================================================
void EndFrame(void)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client = *gpClientInfo;
	ScopedBool scopedInside(client.mbInsideNewEnd, true);

	if ( client.mbIsDrawing  )
	{
		// Must be fetched before 'Render'
		ImGuiMouseCursor Cursor	= ImGui::GetMouseCursor();

		// This function can be called from a 'EndFrame' ImGui hook, in which case no need to call this again
		if( !client.mbInsideHook ){
			ImGui::Render();
		}

		// Detect all DearImgui ImGui managed Textures waiting for updates before backend process them (active on 1.92+)
		client.ManagedTextureUpdate();

		// Prepare the Dear Imgui DrawData for later transmission to Server
		ImDrawData* imDrawData = ImGui::GetDrawData();
		client.ProcessDrawData(imDrawData, Cursor);

		// Detect change to background settings by user, and forward them to server
		if( client.mBGSetting != client.mBGSettingSent )
		{
			CmdBackground* pCmdBackground	= netImguiNew<CmdBackground>();
			*pCmdBackground					= client.mBGSetting;
			client.mBGSettingSent			= client.mBGSetting;
			client.mPendingBackgroundOut.Assign(pCmdBackground);
		}

		if( client.mbIsRemoteDrawing )
		{
		#if NETIMGUI_IMGUI_TEXTURES_ENABLED
			// Clear the ImGui Draw Data while leaving the texture updates intact
			// This allows the backend to process the texture updates/status normally
			// (usually done in Render backend implementation) while not displaying anything.
			if( imDrawData )
			{
				imDrawData->CmdLists.resize(0);
				imDrawData->TotalIdxCount = 0;
				imDrawData->TotalVtxCount = 0;
			#if IMGUI_VERSION_NUM < 19300
				imDrawData->CmdListsCount = 0;
			#endif
			}
		#endif
			// Never lose the original settings, they may get updated after initial connection
			RestoreFrameSettings(client);
		}
	}

	client.mbIsRemoteDrawing	= false;
	client.mbIsDrawing			= false;
	client.mbValidDrawFrame		= false;

	// Remove hooks callback only when completely disconnected, and the context was restored by 'NewFrame'.
	// Note: Not done in 'NewFrame', since this function can also be called by a hook and would be skipped
	if( !client.IsConnected() && !client.IsConnectPending() && !client.IsContextOverriden() ){
		client.ContextRemoveHooks();
	}
}

//=================================================================================================
ImGuiContext* GetContext()
//=================================================================================================
{
	if (!gpClientInfo) return nullptr;

	Client::ClientInfo& client = *gpClientInfo;
	return client.mpContext;
}

//=================================================================================================
// Add/Update a texture, or remove it when there's no data.
// Returns true when the texture data has been queued for the server.
//=================================================================================================
static bool SendClientTexture(Client::ClientInfo& client, ClientTextureID clientTexID, void* pData, uint16_t width, uint16_t height, eTexFormat format, uint32_t dataSize)
{
	// Texture to remove
	if( pData == nullptr )
	{
		client.TextureDestroyCmdAdd(clientTexID);
		return false;
	}

	CmdTexture* pCmdTexture	= client.TextureCmdAllocate(clientTexID, width, height, format, dataSize);
	if( !pCmdTexture ){
		return false;
	}

	memcpy(pCmdTexture->mpTextureData.Get(), pData, dataSize);
	client.TextureCmdAdd(*pCmdTexture);
	return true;
}

//=================================================================================================
void SendDataTexture(ImTextureID textureId, void* pData, uint16_t width, uint16_t height, eTexFormat format, uint32_t dataSize)
//=================================================================================================
{
	if (!gpClientInfo) return;
	Client::ClientInfo& client	= *gpClientInfo;
	const bool bSent			= SendClientTexture(client, ConvertToClientTexID(textureId), pData, width, height, format, dataSize);

	// Detects when user is sending the font texture
#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
	if( bSent )
	{
		ScopedImguiContext scopedCtx(client.mpContext ? client.mpContext : ImGui::GetCurrentContext());
		if( ImGui::GetIO().Fonts && ImGui::GetIO().Fonts->TexID == textureId )
		{
			client.OldFontUpdate();
		}
	}
#else
	IM_UNUSED(bSent);
#endif
}

#if NETIMGUI_IMGUI_TEXTURES_ENABLED
//=================================================================================================
void SendDataTexture(const ImTextureRef& textureRef, void* pData, uint16_t width, uint16_t height, eTexFormat format, uint32_t dataSize)
//=================================================================================================
{
	if (!gpClientInfo) return;
	SendClientTexture(*gpClientInfo, ConvertToClientTexID(textureRef), pData, width, height, format, dataSize);
}
#endif //NETIMGUI_IMGUI_TEXTURES_ENABLED

//=================================================================================================
bool SendFile(const char* filename, const char* defaultFolder, const void* pData, size_t dataSize)
//=================================================================================================
{
#if NETIMGUI_SENDFILE_ENABLED
	// Tested before copying the data, but only 'SendFileAdd' can really tell
	if (!gpClientInfo || !gpClientInfo->IsConnected() || !gpClientInfo->IsFileSizeAccepted(dataSize)) return false;

	if (filename && IsFileBlocked(filename, reinterpret_cast<const uint8_t*>(pData), dataSize)) return false;

	CmdSendFile* pCmdSendFile = CmdSendFile::Create(filename, defaultFolder, pData, dataSize);
	return pCmdSendFile && gpClientInfo->SendFileAdd(pCmdSendFile);
#else
	IM_UNUSED(filename); IM_UNUSED(defaultFolder); IM_UNUSED(pData); IM_UNUSED(dataSize);
	return false;
#endif
}

//=================================================================================================
static void CopyColor(float (&colorOut)[4], const ImVec4& color)
//=================================================================================================
{
	colorOut[0] = color.x;
	colorOut[1] = color.y;
	colorOut[2] = color.z;
	colorOut[3] = color.w;
}

//=================================================================================================
static void SetBackgroundSetting(const ImVec4& bgColor, const ImVec4& textureTint, uint64_t textureId)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client		= *gpClientInfo;
	CopyColor(client.mBGSetting.mClearColor, bgColor);
	CopyColor(client.mBGSetting.mTextureTint, textureTint);
	client.mBGSetting.mTextureId	= textureId;
}

//=================================================================================================
void SetBackground(const ImVec4& bgColor)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client	= *gpClientInfo;
	client.mBGSetting			= NetImgui::Internal::CmdBackground();	// Default texture and tint
	CopyColor(client.mBGSetting.mClearColor, bgColor);
}

//=================================================================================================
void SetBackground(const ImVec4& bgColor, const ImVec4& textureTint )
//=================================================================================================
{
	SetBackgroundSetting(bgColor, textureTint, NetImgui::Internal::CmdBackground::kDefaultTexture);
}

//=================================================================================================
void SetBackground(const ImVec4& bgColor, const ImVec4& textureTint, ImTextureID bgTextureID)
//=================================================================================================
{
	SetBackgroundSetting(bgColor, textureTint, ConvertToClientTexID(bgTextureID));
}

#if NETIMGUI_IMGUI_TEXTURES_ENABLED
//=================================================================================================
void SetBackground(const ImVec4& bgColor, const ImVec4& textureTint, const ImTextureRef& bgTextureRef)
//=================================================================================================
{
	SetBackgroundSetting(bgColor, textureTint, ConvertToClientTexID(bgTextureRef));
}
#endif

//=================================================================================================
void SetCompressionMode(eCompressionMode eMode)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client		= *gpClientInfo;
	client.mClientCompressionMode	= static_cast<uint8_t>(eMode);
}

//=================================================================================================
eCompressionMode GetCompressionMode()
//=================================================================================================
{
	if (!gpClientInfo) return eCompressionMode::kUseServerSetting;

	Client::ClientInfo& client	= *gpClientInfo;
	return static_cast<eCompressionMode>(client.mClientCompressionMode);
}

//=================================================================================================
void SetClientName(const char* clientName)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client = *gpClientInfo;
	StringCopy(client.mName, (clientName == nullptr || clientName[0] == 0 ? "Unnamed" : clientName));
	if( client.IsConnected() )
	{
		CmdClientName* pCmdClientName = netImguiNew<CmdClientName>();
		StringCopy(pCmdClientName->mClientName, client.mName);
		client.mPendingClientNameOut.Assign(pCmdClientName);
	}
}

//=================================================================================================
const char* GetServerName(void)
//=================================================================================================
{
	if (!gpClientInfo || !gpClientInfo->IsConnected()) return "";

	return gpClientInfo->mServerName;
}

//=================================================================================================
void SetFocusOnConnect(bool focusOnConnect)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client	= *gpClientInfo;
	client.mFocusOnConnect		= focusOnConnect;
}

//=================================================================================================
void SetClientPortRetry(uint32_t portRetryCount)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client	= *gpClientInfo;
	client.mClientPortRetry		= portRetryCount;
}

//=================================================================================================
void SetKeyboardInputCallbacks(KeyEventFuncPtr keyEventFunction, CharEventFuncPtr charEventFunction)
//=================================================================================================
{
	if (!gpClientInfo) return;

	Client::ClientInfo& client	= *gpClientInfo;
	client.mKeyEventFunction	= keyEventFunction;
	client.mCharEventFunction	= charEventFunction;
}

//=================================================================================================
bool Startup(void)
//=================================================================================================
{
	if (!gpClientInfo)
	{
		gpClientInfo = netImguiNew<Client::ClientInfo>();
	}

	return Network::Startup();
}

//=================================================================================================
void Shutdown()
//=================================================================================================
{
	if (!gpClientInfo) return;

	Disconnect();
	WaitForClientInactive(*gpClientInfo);
	gpClientInfo->ContextRestore();	// There won't be another 'NewFrame' to do it, when 'Disconnect' was called while drawing
	Network::Shutdown();

	netImguiDeleteSafe(gpClientInfo);
}

//=================================================================================================
uint8_t GetTexture_BitsPerPixel(eTexFormat eFormat)
//=================================================================================================
{
	switch(eFormat)
	{
	case eTexFormat::kTexFmtA8:			return 8*1;
	case eTexFormat::kTexFmtRGBA8:		return 8*4;
	case eTexFormat::kTexFmtCustom:		return 0;
	case eTexFormat::kTexFmt_Invalid:	return 0;
	}
	return 0;
}

//=================================================================================================
uint32_t GetTexture_BytePerLine(eTexFormat eFormat, uint32_t pixelWidth)
//=================================================================================================
{
	uint32_t bitsPerPixel = static_cast<uint32_t>(GetTexture_BitsPerPixel(eFormat));
	return pixelWidth * bitsPerPixel / 8;
	//Note: If adding support to BC compression format, have to take into account 4x4 size alignment
}

//=================================================================================================
uint32_t GetTexture_BytePerImage(eTexFormat eFormat, uint32_t pixelWidth, uint32_t pixelHeight)
//=================================================================================================
{
	return GetTexture_BytePerLine(eFormat, pixelWidth) * pixelHeight;
	//Note: If adding support to BC compression format, have to take into account 4x4 size alignement
}

//=================================================================================================
// Forward a key status change to Dear ImGui (or to the application callback, when assigned)
//=================================================================================================
static inline void AddKeyEvent(const Client::ClientInfo& client, const CmdInput* pCmdInput, CmdInput::NetImguiKeys netimguiKey, ImGuiKey imguiKey)
{
	uint32_t valIndex	= netimguiKey/64;
	uint64_t valMask	= 0x0000000000000001ull << (netimguiKey%64);
#if IMGUI_VERSION_NUM < 18700
	IM_UNUSED(client);
	ImGui::GetIO().KeysDown[imguiKey]	= (pCmdInput->mInputDownMask[valIndex] & valMask) != 0;
#else
	bool bChanged						= (pCmdInput->mInputDownMask[valIndex] ^ client.mPreviousInputState.mInputDownMask[valIndex]) & valMask;
	if( bChanged ){
		const bool bDown = (pCmdInput->mInputDownMask[valIndex] & valMask) != 0;
		if( !client.mKeyEventFunction || !client.mKeyEventFunction(imguiKey, bDown) ){
			ImGui::GetIO().AddKeyEvent(imguiKey, bDown);
		}
	}
#endif
}

//=================================================================================================
// Forward an analog key (gamepad) status change to Dear ImGui
//=================================================================================================
static inline void AddKeyAnalogEvent(const Client::ClientInfo& client, const CmdInput* pCmdInput, CmdInput::NetImguiKeys netimguiKey, ImGuiKey imguiKey)
{
	uint32_t valIndex	= netimguiKey/64;
	uint64_t valMask	= 0x0000000000000001ull << (netimguiKey%64);
	assert(CmdInput::kAnalog_First <= static_cast<uint32_t>(netimguiKey) && static_cast<uint32_t>(netimguiKey) <= CmdInput::kAnalog_Last);
#if IMGUI_VERSION_NUM < 18700
	IM_UNUSED(client); IM_UNUSED(pCmdInput); IM_UNUSED(netimguiKey); IM_UNUSED(imguiKey);
#else
	int indexAnalog		= netimguiKey - CmdInput::kAnalog_First;
	indexAnalog			= indexAnalog >= static_cast<int>(CmdInput::kAnalog_Count) ? CmdInput::kAnalog_Count - 1 : indexAnalog;
	float analogValue	= pCmdInput->mInputAnalog[indexAnalog];
	bool bChanged		= (pCmdInput->mInputDownMask[valIndex] ^ client.mPreviousInputState.mInputDownMask[valIndex]) & valMask;
	bChanged			|= abs(client.mPreviousInputState.mInputAnalog[indexAnalog] - analogValue) > 0.001f;
	if(bChanged){
		ImGui::GetIO().AddKeyAnalogEvent(imguiKey, pCmdInput->mInputDownMask[valIndex] & valMask, analogValue);
	}
#endif
}

//=================================================================================================
// Pairs our network key id with the Dear ImGui key of the version the Client is compiled against.
// (They cannot be computed from each other, older Dear ImGui versions number their keys differently)
//=================================================================================================
struct KeyPair { CmdInput::NetImguiKeys mNetKey; ImGuiKey mImGuiKey; };
#define NETIMGUI_KEY(KEYNAME)	{ CmdInput::KEYNAME, ::KEYNAME }

#if IMGUI_VERSION_NUM >= 18700 && IMGUI_VERSION_NUM < 18837
	#define ImGuiMod_Ctrl		ImGuiKey_ModCtrl
	#define ImGuiMod_Shift		ImGuiKey_ModShift
	#define ImGuiMod_Alt		ImGuiKey_ModAlt
	#define ImGuiMod_Super		ImGuiKey_ModSuper
#endif

static const KeyPair kKeyPairs[] =
{
	NETIMGUI_KEY(ImGuiKey_Tab),
	NETIMGUI_KEY(ImGuiKey_LeftArrow),	NETIMGUI_KEY(ImGuiKey_RightArrow),
	NETIMGUI_KEY(ImGuiKey_UpArrow),		NETIMGUI_KEY(ImGuiKey_DownArrow),
	NETIMGUI_KEY(ImGuiKey_PageUp),		NETIMGUI_KEY(ImGuiKey_PageDown),
	NETIMGUI_KEY(ImGuiKey_Home),		NETIMGUI_KEY(ImGuiKey_End),
	NETIMGUI_KEY(ImGuiKey_Insert),		NETIMGUI_KEY(ImGuiKey_Delete),
	NETIMGUI_KEY(ImGuiKey_Backspace),	NETIMGUI_KEY(ImGuiKey_Space),
	NETIMGUI_KEY(ImGuiKey_Enter),		NETIMGUI_KEY(ImGuiKey_Escape),

#if IMGUI_VERSION_NUM < 18700
	// Only the letters used by the text edit shortcuts (select all, copy, paste, cut, redo, undo)
	NETIMGUI_KEY(ImGuiKey_A), NETIMGUI_KEY(ImGuiKey_C), NETIMGUI_KEY(ImGuiKey_V),
	NETIMGUI_KEY(ImGuiKey_X), NETIMGUI_KEY(ImGuiKey_Y), NETIMGUI_KEY(ImGuiKey_Z),
#else
	NETIMGUI_KEY(ImGuiKey_LeftCtrl),	NETIMGUI_KEY(ImGuiKey_LeftShift),	NETIMGUI_KEY(ImGuiKey_LeftAlt),		NETIMGUI_KEY(ImGuiKey_LeftSuper),
	NETIMGUI_KEY(ImGuiKey_RightCtrl),	NETIMGUI_KEY(ImGuiKey_RightShift),	NETIMGUI_KEY(ImGuiKey_RightAlt),	NETIMGUI_KEY(ImGuiKey_RightSuper),
	NETIMGUI_KEY(ImGuiKey_Menu),
	NETIMGUI_KEY(ImGuiKey_0), NETIMGUI_KEY(ImGuiKey_1), NETIMGUI_KEY(ImGuiKey_2), NETIMGUI_KEY(ImGuiKey_3), NETIMGUI_KEY(ImGuiKey_4),
	NETIMGUI_KEY(ImGuiKey_5), NETIMGUI_KEY(ImGuiKey_6), NETIMGUI_KEY(ImGuiKey_7), NETIMGUI_KEY(ImGuiKey_8), NETIMGUI_KEY(ImGuiKey_9),
	NETIMGUI_KEY(ImGuiKey_A), NETIMGUI_KEY(ImGuiKey_B), NETIMGUI_KEY(ImGuiKey_C), NETIMGUI_KEY(ImGuiKey_D), NETIMGUI_KEY(ImGuiKey_E),
	NETIMGUI_KEY(ImGuiKey_F), NETIMGUI_KEY(ImGuiKey_G), NETIMGUI_KEY(ImGuiKey_H), NETIMGUI_KEY(ImGuiKey_I), NETIMGUI_KEY(ImGuiKey_J),
	NETIMGUI_KEY(ImGuiKey_K), NETIMGUI_KEY(ImGuiKey_L), NETIMGUI_KEY(ImGuiKey_M), NETIMGUI_KEY(ImGuiKey_N), NETIMGUI_KEY(ImGuiKey_O),
	NETIMGUI_KEY(ImGuiKey_P), NETIMGUI_KEY(ImGuiKey_Q), NETIMGUI_KEY(ImGuiKey_R), NETIMGUI_KEY(ImGuiKey_S), NETIMGUI_KEY(ImGuiKey_T),
	NETIMGUI_KEY(ImGuiKey_U), NETIMGUI_KEY(ImGuiKey_V), NETIMGUI_KEY(ImGuiKey_W), NETIMGUI_KEY(ImGuiKey_X), NETIMGUI_KEY(ImGuiKey_Y),
	NETIMGUI_KEY(ImGuiKey_Z),
	NETIMGUI_KEY(ImGuiKey_F1), NETIMGUI_KEY(ImGuiKey_F2), NETIMGUI_KEY(ImGuiKey_F3), NETIMGUI_KEY(ImGuiKey_F4),  NETIMGUI_KEY(ImGuiKey_F5),  NETIMGUI_KEY(ImGuiKey_F6),
	NETIMGUI_KEY(ImGuiKey_F7), NETIMGUI_KEY(ImGuiKey_F8), NETIMGUI_KEY(ImGuiKey_F9), NETIMGUI_KEY(ImGuiKey_F10), NETIMGUI_KEY(ImGuiKey_F11), NETIMGUI_KEY(ImGuiKey_F12),
	NETIMGUI_KEY(ImGuiKey_Apostrophe),		NETIMGUI_KEY(ImGuiKey_Comma),			NETIMGUI_KEY(ImGuiKey_Minus),
	NETIMGUI_KEY(ImGuiKey_Period),			NETIMGUI_KEY(ImGuiKey_Slash),			NETIMGUI_KEY(ImGuiKey_Semicolon),
	NETIMGUI_KEY(ImGuiKey_Equal),			NETIMGUI_KEY(ImGuiKey_LeftBracket),		NETIMGUI_KEY(ImGuiKey_Backslash),
	NETIMGUI_KEY(ImGuiKey_RightBracket),	NETIMGUI_KEY(ImGuiKey_GraveAccent),		NETIMGUI_KEY(ImGuiKey_CapsLock),
	NETIMGUI_KEY(ImGuiKey_ScrollLock),		NETIMGUI_KEY(ImGuiKey_NumLock),			NETIMGUI_KEY(ImGuiKey_PrintScreen),
	NETIMGUI_KEY(ImGuiKey_Pause),
	NETIMGUI_KEY(ImGuiKey_Keypad0), NETIMGUI_KEY(ImGuiKey_Keypad1), NETIMGUI_KEY(ImGuiKey_Keypad2), NETIMGUI_KEY(ImGuiKey_Keypad3), NETIMGUI_KEY(ImGuiKey_Keypad4),
	NETIMGUI_KEY(ImGuiKey_Keypad5), NETIMGUI_KEY(ImGuiKey_Keypad6), NETIMGUI_KEY(ImGuiKey_Keypad7), NETIMGUI_KEY(ImGuiKey_Keypad8), NETIMGUI_KEY(ImGuiKey_Keypad9),
	NETIMGUI_KEY(ImGuiKey_KeypadDecimal),	NETIMGUI_KEY(ImGuiKey_KeypadDivide),	NETIMGUI_KEY(ImGuiKey_KeypadMultiply),
	NETIMGUI_KEY(ImGuiKey_KeypadSubtract),	NETIMGUI_KEY(ImGuiKey_KeypadAdd),		NETIMGUI_KEY(ImGuiKey_KeypadEnter),
	NETIMGUI_KEY(ImGuiKey_KeypadEqual),

#if IMGUI_VERSION_NUM >= 19000
	NETIMGUI_KEY(ImGuiKey_F13), NETIMGUI_KEY(ImGuiKey_F14), NETIMGUI_KEY(ImGuiKey_F15), NETIMGUI_KEY(ImGuiKey_F16), NETIMGUI_KEY(ImGuiKey_F17), NETIMGUI_KEY(ImGuiKey_F18),
	NETIMGUI_KEY(ImGuiKey_F19), NETIMGUI_KEY(ImGuiKey_F20), NETIMGUI_KEY(ImGuiKey_F21), NETIMGUI_KEY(ImGuiKey_F22), NETIMGUI_KEY(ImGuiKey_F23), NETIMGUI_KEY(ImGuiKey_F24),
	NETIMGUI_KEY(ImGuiKey_AppBack),			NETIMGUI_KEY(ImGuiKey_AppForward),
#endif
#if IMGUI_VERSION_NUM >= 19200
	NETIMGUI_KEY(ImGuiKey_Oem102),
#endif

	// Gamepad
	NETIMGUI_KEY(ImGuiKey_GamepadStart),		NETIMGUI_KEY(ImGuiKey_GamepadBack),
	NETIMGUI_KEY(ImGuiKey_GamepadFaceUp),		NETIMGUI_KEY(ImGuiKey_GamepadFaceDown),
	NETIMGUI_KEY(ImGuiKey_GamepadFaceLeft),		NETIMGUI_KEY(ImGuiKey_GamepadFaceRight),
	NETIMGUI_KEY(ImGuiKey_GamepadDpadUp),		NETIMGUI_KEY(ImGuiKey_GamepadDpadDown),
	NETIMGUI_KEY(ImGuiKey_GamepadDpadLeft),		NETIMGUI_KEY(ImGuiKey_GamepadDpadRight),
	NETIMGUI_KEY(ImGuiKey_GamepadL1),			NETIMGUI_KEY(ImGuiKey_GamepadR1),
	NETIMGUI_KEY(ImGuiKey_GamepadL2),			NETIMGUI_KEY(ImGuiKey_GamepadR2),
	NETIMGUI_KEY(ImGuiKey_GamepadL3),			NETIMGUI_KEY(ImGuiKey_GamepadR3),
	NETIMGUI_KEY(ImGuiKey_GamepadLStickUp),		NETIMGUI_KEY(ImGuiKey_GamepadLStickDown),
	NETIMGUI_KEY(ImGuiKey_GamepadLStickLeft),	NETIMGUI_KEY(ImGuiKey_GamepadLStickRight),
	NETIMGUI_KEY(ImGuiKey_GamepadRStickUp),		NETIMGUI_KEY(ImGuiKey_GamepadRStickDown),
	NETIMGUI_KEY(ImGuiKey_GamepadRStickLeft),	NETIMGUI_KEY(ImGuiKey_GamepadRStickRight),

	// Keyboard modifiers
	{ CmdInput::ImGuiKey_ReservedForModCtrl,	ImGuiMod_Ctrl },
	{ CmdInput::ImGuiKey_ReservedForModShift,	ImGuiMod_Shift },
	{ CmdInput::ImGuiKey_ReservedForModAlt,		ImGuiMod_Alt },
	{ CmdInput::ImGuiKey_ReservedForModSuper,	ImGuiMod_Super },
#endif
};
#undef NETIMGUI_KEY

//=================================================================================================
bool ProcessInputData(Client::ClientInfo& client)
//=================================================================================================
{
	// The Server sends the clipboard before the input using it (paste), and both can be received at any
	// time by the communication thread. Taking the input first makes sure to never miss its clipboard
	// What was pressed must be taken before the input (see 'Communications_Incoming_Input')
	uint64_t pressedKeyMask[IM_ARRAYSIZE(client.mPressedKeyMask)];
	for(int i(0); i<IM_ARRAYSIZE(pressedKeyMask); ++i){
		pressedKeyMask[i]			= client.mPressedKeyMask[i].exchange(0);
	}
	const uint64_t pressedMouseMask	= client.mPressedMouseMask.exchange(0);
	CmdInput* pCmdInputNew			= client.mPendingInputIn.Release();

	// Update the current clipboard data received from Server
	CmdClipboard* pCmdClipboardNew	= client.mPendingClipboardIn.Release();
	if( pCmdClipboardNew ){
		netImguiDeleteSafe(client.mpCmdClipboard);
		client.mpCmdClipboard = pCmdClipboardNew;
	}

	// Update the keyboard/mouse/gamepad inputs
	bool hasNewInput		= pCmdInputNew != nullptr;
	CmdInput* pCmdInput		= hasNewInput ? pCmdInputNew : client.mpCmdInputPending;
	ImGuiIO& io				= ImGui::GetIO();

	if (pCmdInput)
	{
		const float wheelY		= pCmdInput->mMouseWheelVert - client.mPreviousInputState.mMouseWheelVertPrev;
		const float wheelX		= pCmdInput->mMouseWheelHoriz - client.mPreviousInputState.mMouseWheelHorizPrev;
		io.DisplaySize			= ImVec2(pCmdInput->mScreenSize[0], pCmdInput->mScreenSize[1]);
#if NETIMGUI_IMGUI_TEXTURES_ENABLED
		client.mFontServerScale = pCmdInput->mFontDPIScaling;
#else
		// User assigned a function callback handling FontScaling,
		// use it to request a Font update on DPI scaling change on the server
		if (gpClientInfo->mOldFontCreationFunction != nullptr)
		{
			io.FontGlobalScale = 1.f;
			if(abs(gpClientInfo->mOldFontDPIScalingLastCheck - pCmdInput->mFontDPIScaling) > 0.01f)
			{
				gpClientInfo->mOldFontDPIScalingLastCheck = pCmdInput->mFontDPIScaling;
				gpClientInfo->mOldFontCreationFunction(gpClientInfo->mFontServerScale, pCmdInput->mFontDPIScaling);
				if( client.OldFontIsChanged() )
				{
					client.mFontServerScale = pCmdInput->mFontDPIScaling;
				}
			}
		}
		// Client doesn't support regenerating the font at new DPI
		// Use FontGlobalScale to affect rendering size, resulting in blurrier result
		else
		{
			io.FontGlobalScale = pCmdInput->mFontDPIScaling;
		}
#endif

#if IMGUI_VERSION_NUM < 18700
		io.MousePos			= ImVec2(pCmdInput->mMousePos[0], pCmdInput->mMousePos[1]);
		io.MouseWheel		= wheelY;
		io.MouseWheelH		= wheelX;
		for (uint32_t i(0); i < CmdInput::NetImguiMouseButton::ImGuiMouseButton_COUNT; ++i) {
			io.MouseDown[i] = (pCmdInput->mMouseDownMask & (0x0000000000000001ull << i)) != 0;
		}
#endif

#if IMGUI_VERSION_NUM >= 18700
		// Press what was both pressed and released in inputs we never processed. The release is then
		// detected below, and Dear ImGui spreads them over 2 frames
		{
			CmdInput tapInput;
			for(int i(0); i<IM_ARRAYSIZE(tapInput.mInputDownMask); ++i){
				tapInput.mInputDownMask[i] = client.mPreviousInputState.mInputDownMask[i] | (pressedKeyMask[i] & ~pCmdInput->mInputDownMask[i]);
			}
			for( const KeyPair& key : kKeyPairs )
			{
				const uint32_t netKey = static_cast<uint32_t>(key.mNetKey);
				if( netKey < CmdInput::kAnalog_First || netKey > CmdInput::kAnalog_Last )
					AddKeyEvent(client, &tapInput, key.mNetKey, key.mImGuiKey);
			}
			memcpy(client.mPreviousInputState.mInputDownMask, tapInput.mInputDownMask, sizeof(tapInput.mInputDownMask));

			const uint64_t mouseTapped = pressedMouseMask & ~pCmdInput->mMouseDownMask & ~client.mPreviousInputState.mMouseDownMask;
			if( mouseTapped ){
				io.AddMousePosEvent(pCmdInput->mMousePos[0], pCmdInput->mMousePos[1]);
				for(int i(0); i<CmdInput::NetImguiMouseButton::ImGuiMouseButton_COUNT; ++i){
					if( mouseTapped & (0x0000000000000001ull << i) ){
						io.AddMouseButtonEvent(i, true);
					}
				}
				client.mPreviousInputState.mMouseDownMask |= mouseTapped;
			}
		}
#endif

		for( const KeyPair& key : kKeyPairs )
		{
			const uint32_t netKey = static_cast<uint32_t>(key.mNetKey);
			if( netKey >= CmdInput::kAnalog_First && netKey <= CmdInput::kAnalog_Last )
				AddKeyAnalogEvent(client, pCmdInput, key.mNetKey, key.mImGuiKey);
			else
				AddKeyEvent(client, pCmdInput, key.mNetKey, key.mImGuiKey);
		}

#if IMGUI_VERSION_NUM < 18700
		io.KeyShift		= pCmdInput->IsKeyDown(CmdInput::NetImguiKeys::ImGuiKey_ReservedForModShift);
		io.KeyCtrl		= pCmdInput->IsKeyDown(CmdInput::NetImguiKeys::ImGuiKey_ReservedForModCtrl);
		io.KeyAlt		= pCmdInput->IsKeyDown(CmdInput::NetImguiKeys::ImGuiKey_ReservedForModAlt);
		io.KeySuper		= pCmdInput->IsKeyDown(CmdInput::NetImguiKeys::ImGuiKey_ReservedForModSuper);
#else
		// Mouse
		io.AddMouseWheelEvent(wheelX, wheelY);
		io.AddMousePosEvent(pCmdInput->mMousePos[0], pCmdInput->mMousePos[1]);
		for(int i(0); i<CmdInput::NetImguiMouseButton::ImGuiMouseButton_COUNT; ++i){
			uint64_t valMask = 0x0000000000000001ull << i;
			if((pCmdInput->mMouseDownMask ^ client.mPreviousInputState.mMouseDownMask) & valMask){
				io.AddMouseButtonEvent(i, pCmdInput->mMouseDownMask & valMask);
			}
		}
#endif
		uint16_t character;
		io.InputQueueCharacters.resize(0);
		while (client.mPendingKeyIn.ReadData(&character)){
			ImWchar ConvertedKey = static_cast<ImWchar>(character);
			if( !client.mCharEventFunction || !client.mCharEventFunction(ConvertedKey) ){
				io.AddInputCharacter(ConvertedKey);
			}
		}

		static_assert(sizeof(client.mPreviousInputState.mInputDownMask) == sizeof(pCmdInput->mInputDownMask), "Array size should match");
		static_assert(sizeof(client.mPreviousInputState.mInputAnalog) == sizeof(pCmdInput->mInputAnalog), "Array size should match");
		memcpy(client.mPreviousInputState.mInputDownMask, pCmdInput->mInputDownMask, sizeof(client.mPreviousInputState.mInputDownMask));
		memcpy(client.mPreviousInputState.mInputAnalog, pCmdInput->mInputAnalog, sizeof(client.mPreviousInputState.mInputAnalog));
		client.mPreviousInputState.mMouseDownMask		= pCmdInput->mMouseDownMask;
		client.mPreviousInputState.mMouseWheelVertPrev	= pCmdInput->mMouseWheelVert;
		client.mPreviousInputState.mMouseWheelHorizPrev	= pCmdInput->mMouseWheelHoriz;
		client.mServerCompressionEnabled				= pCmdInput->mCompressionUse;
		if( pCmdInput->mCompressionSkip ){
			client.mServerCompressionSkip				= true; // std::atomic<bool> has no '|=' operator, keep the same 'sticky flag' behavior
		}
	}

	if( hasNewInput ){
		netImguiDeleteSafe(client.mpCmdInputPending);
		client.mpCmdInputPending = pCmdInputNew;
	}
	return hasNewInput;
}

} // namespace NetImgui

#endif //NETIMGUI_ENABLED

#include "NetImgui_WarningReenable.h"
