#pragma once

#include <string>
#include <Private/NetImgui_Shared.h>
#include <Private/NetImgui_Network.h>

//=================================================================================================
// SELECT RENDERING/OS API HERE
//=================================================================================================
#define HAL_API_PLATFORM_WIN32_DX11		1
#define HAL_API_PLATFORM_GLFW_GL3		0														// Note: Currently doesn't work on VS2026
#define HAL_API_PLATFORM_SOKOL			0														// Sokol Lib needs to be updated to latest Dear ImGui 1.92 support for this to work
#define HAL_API_RENDERTARGET_INVERT_Y	(HAL_API_PLATFORM_GLFW_GL3 || HAL_API_PLATFORM_SOKOL)	// Invert client render target Y axis (since OpenGL start texture UV from BottomLeft instead of DirectX TopLeft)
//=================================================================================================

//=================================================================================================
// SERVER SETTINGS
// Only used by the Server. Can be modified here, or overridden by the build settings
//=================================================================================================
//-------------------------------------------------------------------------------------------------
// Ask the user before accepting an unknown client.
// Note:	Known clients are the ones on the same computer, and the ones reached with a configuration
//			of the Server. The answer is per address, and remembered until the Server closes.
// Note:	Until accepted, nothing sent by the client is used, and it doesn't receive any content
//			(including the user and computer name, see 'HAL_GetServerName').
// Note:	This isn't an authentication, another program or computer could be using that address.
//-------------------------------------------------------------------------------------------------
#ifndef NETIMGUI_SERVER_APPROVAL_ENABLED
	#define NETIMGUI_SERVER_APPROVAL_ENABLED	1
#endif

//-------------------------------------------------------------------------------------------------
// Share the clipboard of this computer with the client in use, for copy/paste between them.
// Note:	When enabled, the user can still turn it off in the Server settings.
// Note:	When disabled, the clipboard is never read or modified for a client. Copy/paste inside of
//			the same client still works, with its own text.
//-------------------------------------------------------------------------------------------------
#ifndef NETIMGUI_SERVER_CLIPBOARD_ENABLED
	#define NETIMGUI_SERVER_CLIPBOARD_ENABLED	1
#endif

//-------------------------------------------------------------------------------------------------
// Only accept files of clients on the same computer or local network (private, link-local or same
// IPv6 subnet address). Clients reached through a VPN or a relay can have such an address too.
// Note:	Files are only accepted with 'NETIMGUI_SENDFILE_ENABLED' (see 'NetImgui_Api.h')
//-------------------------------------------------------------------------------------------------
#ifndef NETIMGUI_SENDFILE_LOCAL_ONLY
	#define NETIMGUI_SENDFILE_LOCAL_ONLY		1
#endif

//-------------------------------------------------------------------------------------------------
// Biggest file accepted, in megabytes (1 to 4095).
// Note:	Clients receive this value when connecting, and don't send files bigger than that.
//			A client doing it anyway gets disconnected.
//-------------------------------------------------------------------------------------------------
#ifndef NETIMGUI_SENDFILE_SIZE_MAX_MB
	#define NETIMGUI_SENDFILE_SIZE_MAX_MB		256
#endif

// Clients can ask to save a file on this computer (after its user accepted it).
// Needs the 'HAL_' functions at the end of this file, only implemented on Windows at the moment.
#if NETIMGUI_SENDFILE_ENABLED && defined(_WIN32) && (HAL_API_PLATFORM_WIN32_DX11 || HAL_API_PLATFORM_GLFW_GL3)
#define SERVER_SENDFILE_ENABLED			1
#else
#define SERVER_SENDFILE_ENABLED			0
#endif

#ifndef NETIMGUI_SERVER_APP_TITLE
#define NETIMGUI_SERVER_APP_TITLE		"NetImgui Server"										// Main window title, can be overridden by the build settings
#endif

// Forward declare
namespace NetImguiServer { namespace RemoteClient { struct Client; } }
namespace NetImgui { namespace Internal { struct CmdTexture; } }

namespace NetImguiServer { namespace App
{
	struct WindowPlacement
	{
		int x				= 0;
		int y				= 0;
		int w				= 0;
		int h				= 0;
		bool isMaximized	= false;
	};

	//=============================================================================================
	// Code specific to 'NetImgui Server' application and needed inside platform specific code
	//=============================================================================================
	// Additional initialisation needed by 'NetImGui Server' and not part of default ImGui sample code
	bool			Startup(const char* CmdLine);
	// Prepare for shutdown of application
	void			Shutdown();
	// Receive rendering request of each Remote client and output it to their own RenderTarget
	void			UpdateClientDraw();
	// Save server window placement (to restore it on next start)
	void			UpdateWindowPlacement(int x, int y, int w, int h, bool isMaximized);
	// Get last server window placement
	WindowPlacement	GetWindowPlacement();
	// Add a new remote client config to our list (to attempt connexion)
	bool			AddTransientClientConfigFromString(const char* string);
	// Initialize the font atlas used by the Serve
	void			LoadFonts();

	// Descriptor of each textures by Server. Format always RGBA8
	struct ServerTexture
	{
		inline				ServerTexture(){ mTexData.Status = ImTextureStatus_Destroyed; mTexData.RefCount = 1; }
		inline bool		IsValid()const { return mTexData.Status != ImTextureStatus_WantCreate && mTexData.Status != ImTextureStatus_Destroyed; }
		inline void		MarkForDelete(){ mTexData.WantDestroyNextFrame = true; mTexData.UnusedFrames = 0; }
		ImTextureData	mTexData;					// Struct used by backend for texture support
		ImTextureID		mClientTexID;				// Client UserID associated with this texture
		uint64_t		mCustomData			= 0u;	// Memory available to custom command
		uint64_t		mLastFrameUsed		= 0u;	// Last draw frame this texture was used (needed for resources release)
		int32_t			mOwnerClientIndex	= -1;	// Client that created this texture (if any)
		uint8_t			mIsCustom			= 0u;	// Format handled by custom version of NetImguiServer modified by library user
		uint8_t			mIsUpdatable		= 0u;	// True when textures can be updated (font)
	};

	//=============================================================================================
	// Handling of texture data
	//=============================================================================================
	ServerTexture*	CreateTexture(const NetImgui::Internal::CmdTexture& cmdTexture, uint32_t customDataSize);
	void			CopyTexturePixels_RGBA32(uint32_t* pDest, const uint8_t* pSrc, NetImgui::eTexFormat srcFormat, size_t pixelCount);

	// Library users can implement their own texture format (on client/server). Useful for vidoe streaming, new format, etc.
	bool			CreateTexture_Custom(ServerTexture& serverTexture, const NetImgui::Internal::CmdTexture& cmdTexture, uint32_t customDataSize);
	bool			DestroyTexture_Custom(ServerTexture& serverTexture, const NetImgui::Internal::CmdTexture& cmdTexture, uint32_t customDataSize);

	//=============================================================================================
	// Note (H)ardware (A)bstraction (L)ayer
	//		When porting the 'NetImgui Server' application to other platform,
	//		theses are the few functions needed to be supported by each specific API that
	//		are not already supported by de 'Dear ImGui' provided backends
	//=============================================================================================
	// Additional initialisation that are platform specific
	bool			HAL_Startup(const char* CmdLine);
	// Prepare for shutdown of application, with platform specific code
	void			HAL_Shutdown();
	// Receive a platform specific socket, and return us with info on the connection
	bool			HAL_GetSocketInfo(NetImgui::Internal::Network::SocketInfo* pClientSocket, char* pOutHostname, size_t HostNameLen, int& outPort);
	// Numeric address of the other side of a connection, and if it is on this computer (return false when unknown)
	bool			HAL_GetSocketAddress(NetImgui::Internal::Network::SocketInfo* pClientSocket, std::string& outAddress, bool& outIsThisComputer);
	// Return true when the other side of a connection is on this computer, or its local network (return false when unknown)
	bool			HAL_IsLocalNetwork(NetImgui::Internal::Network::SocketInfo* pClientSocket);
	// Provide the current user setting folder (used to save the shared config file)
	const char*		HAL_GetUserSettingFolder();
	// Provide the name identifying this server to the clients (user and host name when available)
	const char*		HAL_GetServerName();
	// Return true when new content should be retrieved from Clipboard (avoid constantly reading/converting content)
	bool			HAL_GetClipboardUpdated();
	// Return true when the program that filled the clipboard asked for its content to be left alone (password managers)
	bool			HAL_IsClipboardPrivate();
	// Receive a ImDrawData drawlist and render it to backbuffer
	void			HAL_RenderDrawData(ImDrawData* pDrawData);
	// Receive a ImDrawData drawlist and request Dear ImGui's backend to output it into a texture
	void			HAL_RenderDrawData(RemoteClient::Client& client, ImDrawData* pDrawData);
	// Allocate a RenderTarget that each client will use to output their ImGui drawing into.
	bool			HAL_CreateRenderTarget(uint16_t Width, uint16_t Height, void*& pOutRT, ImTextureData& OutTexture);
	// Free a RenderTarget resource
	void			HAL_DestroyRenderTarget(void*& pOutRT, ImTextureData& OutTexture);
#if SERVER_SENDFILE_ENABLED
	// Let the user pick where to save a file received from a client. Waits for the answer, returns false when canceled.
	// Texts are UTF8. 'receiveFolder' comes from the Server settings (absolute, or relative to the Server executable)
	// and 'clientFolder' from the client (relative to 'receiveFolder')
	bool			HAL_SelectSaveFile(const char* title, const char* receiveFolder, const char* clientFolder, const char* defaultFilename, std::string& outPath);
	// Ask the user to confirm something risky. Waits for the answer, 'No' being the default one
	bool			HAL_ConfirmWarning(const char* title, const char* message);
	// Write a file received from a client, replacing the existing one. The path comes from 'HAL_SelectSaveFile'.
	// 'outError' receives the reason of a failure (UTF8)
	bool			HAL_SaveFile(const char* path, const uint8_t* pData, uint64_t dataSize, std::string& outError);
#endif
}}
