#pragma once

#include "NetImgui_Shared.h"
#include "NetImgui_CmdPackets.h"
#include <mutex>

//=================================================================================================
// Forward Declares
//=================================================================================================
namespace NetImgui { namespace Internal { namespace Network { struct SocketInfo; } } }

namespace NetImgui { namespace Internal { namespace Client
{

//=================================================================================================
// Keeps a list of ImGui context values NetImgui overrides (to restore)
//=================================================================================================
struct SavedImguiContext
{
	void					Save(ImGuiContext* copyFrom);
	void					Restore(ImGuiContext* copyTo);
	const char*				mBackendPlatformName								= nullptr;
	const char*				mBackendRendererName								= nullptr;
	ImGuiBackendFlags		mBackendFlags										= 0;
	ImGuiConfigFlags		mConfigFlags										= 0;
	bool					mDrawMouse											= false;
	bool					mSavedContext										= false;
	bool					mAutoDPIConfig										= false;	// Only used with NETIMGUI_HAS_VIEWPORT_DPI
	char					mPadding[5]											= {};
	void*					mClipboardUserData									= nullptr;
#if IMGUI_VERSION_NUM < 19110
	const char*				(*mGetClipboardTextFn)(void*)						= nullptr;
	void					(*mSetClipboardTextFn)(void*, const char*)			= nullptr;
#else
	const char*				(*mGetClipboardTextFn)(ImGuiContext*)				= nullptr;
	void					(*mSetClipboardTextFn)(ImGuiContext*, const char*)	= nullptr;
#endif
#if IMGUI_VERSION_NUM < 18700
	int						mKeyMap[ImGuiKey_COUNT]								= {};
#endif
#if !NETIMGUI_IMGUI_TEXTURES_ENABLED
	float					mOldFontGlobalScale									= 1.f;	// Size of 1st font before NetImGui took over (used to restore Font DPI)
	float					mOldFontGeneratedSize								= 0.f;
#endif
};

//=================================================================================================
// Keep all Client infos needed for communication with server
//=================================================================================================
struct ClientInfo
{
	using BufferKeys	= Ringbuffer<uint16_t, 1024>;
	using TimePoint		= std::chrono::time_point<std::chrono::steady_clock>;

	struct InputState
	{
		uint64_t	mInputDownMask[(CmdInput::ImGuiKey_COUNT+63)/64]	= {};
		float		mInputAnalog[CmdInput::kAnalog_Count]				= {};
		uint64_t	mMouseDownMask										= {0};
		float		mMouseWheelVertPrev									= {0.f};
		float		mMouseWheelHorizPrev								= {0.f};
	};
										ClientInfo();
										~ClientInfo();
	void								ContextInitialize();
	void								ContextOverride();
	void								ContextRestore();
	void								ContextRemoveHooks();
	inline bool							IsContextOverriden()const;
	inline bool							IsConnected()const;
	inline bool							IsConnectPending()const;
	inline bool							IsActive()const;

	CmdTexture*							TextureCmdAllocate(ClientTextureID clientTexID, uint16_t width, uint16_t height, eTexFormat format, uint32_t& dataSizeInOut);
	void								TextureCmdAdd(CmdTexture& cmdTexture);
	void								TextureDestroyCmdAdd(ClientTextureID clientTexID);
	void								TextureCmdServerAdd(CmdTexture& cmdTexture);		// Add CmdTexture to list of command waiting for send off to Server
	void								TextureCmdRelease();							// Free tracked CmdTexture that are not needed anymore
	void								ManagedTextureClear();
	void								ManagedTextureUpdate(bool bResendAll=false);		// Process Backend ImGui textures

	bool								SendFileAdd(CmdSendFile* pCmdSendFile);
	inline bool							IsFileSizeAccepted(uint64_t fileSize)const{ return mServerFileSizeMaxMB > 0 && fileSize <= mServerFileSizeMaxMB*kMegabyte; }
	void								SendFileClear();

	void								ProcessDrawData(const ImDrawData* pDearImguiData, ImGuiMouseCursor mouseCursor);

	// Connection identity helpers (see 'mConnectionEpoch')
	uint32_t							ConnectionTerminate();							// Request termination of the current connection, returns the new epoch
	uint32_t							ConnectionStart();								// Claim the current epoch for a new connection attempt
	bool								ConnectionIsTerminated(uint32_t epoch)const;	// True when the connection owning 'epoch' is no longer the current one

	//---------------------------------------------------------------------------------------------
	// 8 bytes aligned members (kept first, so they never need padding in 32 bits)
	//---------------------------------------------------------------------------------------------
	TimePoint							mLastOutgoingDrawCheckTime;				// When we last checked if we have a pending draw command to send
	TimePoint							mLastOutgoingDrawTime;					// When we last sent an updated draw command to the server
	BufferKeys							mPendingKeyIn;							// Keys pressed received. Results of 2 CmdInputs are concatenated if received before being processed
	CmdHeader							mCmdHeaderRcv;							// Used to get info on the next incoming command from Server
	CmdBackground						mBGSetting;								// Current value assigned to background appearance by user
	CmdBackground						mBGSettingSent;							// Last sent value to remote server
	uint64_t							mFrameIndex					= {0};		// Incremented every time we send a DrawFrame Command
	uint64_t							mClientTextureIDNext		= {0};		// Next available ID to assign to new Dear ImGui managed textures
	InputState							mPreviousInputState;					// Keeping track of last keyboard/mouse state
	std::atomic<uint64_t>				mPressedKeyMask[(CmdInput::ImGuiKey_COUNT+63)/64]	= {};	// Keys down in any input received since last processed one
	std::atomic<uint64_t>				mPressedMouseMask			= {0};		// Same, for mouse buttons

	//---------------------------------------------------------------------------------------------
	// Atomics
	//---------------------------------------------------------------------------------------------
	std::mutex							mTextureServerLock;						// Lock to prevent thread contention on the list of texure cmd waiting to be sent to the NetImgui Server
	std::mutex							mSendFileLock;							// Lock protecting 'mSendFilePending'
	std::atomic<Network::SocketInfo*>	mpSocketPending				= {nullptr};// Hold socket info until communication is established
	std::atomic<Network::SocketInfo*>	mpSocketComs				= {nullptr};// Socket used for communications with server
	std::atomic<Network::SocketInfo*>	mpSocketListen				= {nullptr};// Socket used to wait for communication request from server
	std::atomic<uint32_t>				mConnectionEpoch			= {0};		// Incremented on every request to terminate Client/Server coms
	std::atomic<uint32_t>				mConnectionEpochActive		= {0};		// Epoch the active (or about to start) communication loop belongs to
	std::atomic<CmdTexture*>			mTextureServerPending		= {nullptr};// List of texture commands waiting to be send to Sever (single linked list with oldest item at the head). Atomic so the unlocked 'is the list empty' fast check in Communications_Outgoing_Textures() is well defined (list content itself remains lock protected)

	//---------------------------------------------------------------------------------------------
	// Misc
	//---------------------------------------------------------------------------------------------
	char								mName[64]					= {};
	char								mServerName[64]				= {};		// Name sent by the connected Server (its user and host name)
	ImVector<CmdTexture*>				mTextureCmdTracked;						// List of texture commands to create textures used by this client (note for large texture count, should be replace with a unordered_map for fast operations)
	ImVector<CmdSendFile*>				mSendFilePending;						// Files waiting to be sent to Server, oldest first
	ImVector<ClientTextureID>			mTexturesManagedList;					// Keep a list of managed textures we sent to Server (used to detect Dear ImGui managed textures changes)
	ExchangePtr<CmdDrawFrame>			mPendingFrameOut;
	ExchangePtr<CmdBackground>			mPendingBackgroundOut;
	ExchangePtr<CmdInput>				mPendingInputIn;
	ExchangePtr<CmdClipboard>			mPendingClipboardIn;					// Clipboard content received from Server and waiting to be taken by client
	ExchangePtr<CmdClipboard>			mPendingClipboardOut;					// Clipboard content copied on Client and waiting to be sent to Server
	ExchangePtr<CmdClientName>			mPendingClientNameOut;					// Client name changed while connected and waiting to be sent to Server
	ImGuiContext*						mpContext					= nullptr;	// Context that the remote drawing should use (the one active when connection request happened)
	PendingCom							mPendingRcv;							// Data being currently received from Server
	PendingCom							mPendingSend;							// Data being currently sent to Server
	CmdInput*							mpCmdInputPending			= {nullptr};// Last Input Command from server, waiting to be processed by client
	CmdClipboard*						mpCmdClipboard				= {nullptr};// Last received clipboad command
	CmdDrawFrame*						mpCmdDrawLast				= {nullptr};// Last sent Draw Command. Used by data compression, to generate delta between previous and current frame
	ImVec2								mSavedDisplaySize			= {0, 0};	// Save original display size on 'NewFrame' and restore it on 'EndFrame' (making sure size is still valid after a disconnect)
	SavedImguiContext					mSavedContextValues;					// Oiginal ImGui context values that will be restored on disconnect
	ThreadFunctPtr						mThreadFunction				= {nullptr};// Function to use when laucnhing new threads
	KeyEventFuncPtr						mKeyEventFunction			= nullptr;	// Optional application handler of the keyboard keys received from server
	CharEventFuncPtr					mCharEventFunction			= nullptr;	// Optional application handler of the input characters received from server
	std::atomic_bool					mbClientThreadActive;					// True when connected and communicating with Server
	std::atomic_bool					mbListenThreadActive;					// True when listening from connection request from Server
	std::atomic_bool					mbComInitActive;						// True when attempting to initialize a new connection
	std::atomic_bool					mbDisconnectListen			= {false};	// Terminate waiting connection from Server
	bool								mbTextureCmdUpdated			= {false};	// True if there are some pending tracked textures waiting to be removed
	bool								mbIsDrawing					= {false};	// We are inside a 'NetImgui::NewFrame' / 'NetImgui::EndFrame' (even if not for a remote draw)
	bool								mbIsRemoteDrawing			= {false};	// True if the rendering it meant for the remote netImgui server
	bool								mbInsideHook				= {false};	// Currently inside ImGui hook callback
	bool								mbInsideNewEnd				= {false};	// Currently inside NetImgui::NewFrame() or NetImgui::EndFrame() (prevents recusrive hook call)
	bool								mbValidDrawFrame			= {false};	// If we should forward the drawdata to the server at the end of ImGui::Render()
	bool								mServerForceConnectEnabled	= {true};	// If another NetImguiServer can take connection away from the one currently active
	bool								mFocusOnConnect				= false;	// If the NetImguiServer should select this client's window when connected
	uint8_t								mClientCompressionMode		= {eCompressionMode::kUseServerSetting};
	std::atomic<bool>					mServerCompressionEnabled	= {false};	// If Server would like compression to be enabled (mClientCompressionMode value can override this value)
	std::atomic<bool>					mServerCompressionSkip		= {false};	// Force ignore compression setting for 1 frame
	uint8_t								mPADDING0[1]				= {};		// Aligns the next member
	uint32_t							mClientPortRetry			= NETIMGUI_CLIENT_PORT_RETRY;	// Additional ports 'ConnectFromApp' can try
	uint16_t							mServerFileSizeMaxMB		= {0};		// Biggest file accepted by the connected Server, in megabytes. 0 when not accepted (see 'NetImgui::SendFile')
	uint8_t								mPADDING[sizeof(void*) == 8 ? 2 : 6] = {};	// Aligns the next member, and the struct size (pointers and ImVector are smaller in 32 bits)
	float								mFontSavedScaling			= {0.f};	// Original Font scaling before our override between NewFrame / EndFrame
	std::atomic<float>					mFontServerScale			= {1.f};	// Desired Font DPI Scaling by the NetImgui Server
	std::atomic<float>					mDesiredFps					= {30.f};	// How often we should update the remote drawing. Received from server
	ImGuiID								mhImguiHookNewframe			= {0};
	ImGuiID								mhImguiHookEndframe			= {0};
	uint32_t							mContextOverrideEpoch		= {0};		// Connection that the context was overridden for (see 'mConnectionEpochActive')

#if !NETIMGUI_IMGUI_TEXTURES_ENABLED	// Method and data to track old font system status
	bool								OldFontIsChanged()const;				// Detect Font atlas changes
	void								OldFontUpdate();						// Update the font change tracking info
	ImVector<float>						mOldFontSizes;							// List of point size of each font (used to detect font changes)
	ImVector<int>						mOldFontGlyphCount;						// List of glyph count for each font
	uint64_t							mOldFontTextureID			= {0};		// Used to detect textureID change [Before ImGui 1.92, old Font Atlas]
	FontCreateFuncPtr					mOldFontCreationFunction	= {nullptr};// Method to call to generate the remote ImGui font. By default, re-use the local font, but this doesn't handle native DPI scaling on remote server. //NOTE: Unused by Dear imGui 1.92+
	bool								mbOldFontUploaded			= {false};	// Auto detect if font was sent to server
	float								mOldFontDPIScalingLastCheck	= {0.f};	// Keep track of last DPI value check we did
#endif

// Prevent warnings about implicitly created copy
protected:
	ClientInfo(const ClientInfo&)		= delete;
	ClientInfo(const ClientInfo&&)		= delete;
	void operator=(const ClientInfo&)	= delete;
};

//=================================================================================================
// Main communication loop threads that are run in separate threads
//=================================================================================================
void CommunicationsConnect(void* pClientVoid);
void CommunicationsHost(void* pClientVoid);

}}} // namespace NetImgui::Internal::Client

#include "NetImgui_Client.inl"
