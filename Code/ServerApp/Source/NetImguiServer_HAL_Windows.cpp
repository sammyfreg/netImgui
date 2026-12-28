#include "NetImguiServer_App.h"

//=================================================================================================
// HAL functions shared by every Windows build of the Server (DirectX11 and GLFW)
//=================================================================================================
#if defined(_WIN32) && (HAL_API_PLATFORM_WIN32_DX11 || HAL_API_PLATFORM_GLFW_GL3)

#include <Private/NetImgui_Shared.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <shlobj_core.h>
#include <WinSock2.h>
#include <WS2tcpip.h>
#include "../resource.h"
#include "imgui.h"

namespace NetImguiServer { namespace App
{

//=================================================================================================
// HAL STARTUP
// Additional initialisation that are platform specific
//=================================================================================================
bool HAL_Startup(const char* CmdLine)
{
	UNREFERENCED_PARAMETER(CmdLine);

	// Change the icon for hwnd's window class.
	HICON appIconBig				= LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_NETIMGUIAPP));
	HICON appIconSmall				= LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_SMALL));
	ImGuiViewport* main_viewport	= ImGui::GetMainViewport();
	HWND hwnd						= reinterpret_cast<HWND>(main_viewport->PlatformHandleRaw);
	SendMessage(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIconBig));
	SendMessage(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIconSmall));
	return true;
}

//=================================================================================================
// HAL GET SOCKET INFO
// Take a platform specific socket (based on the NetImguiNetworkXXX.cpp implementation) and
// fetch informations about the client IP connected
//=================================================================================================
bool HAL_GetSocketInfo(NetImgui::Internal::Network::SocketInfo* pClientSocket, char* pOutHostname, size_t HostNameLen, int& outPort)
{
	sockaddr_storage socketAdr;	// Large enough for IPv4 and IPv6
	int sizeSocket(sizeof(socketAdr));
	SOCKET* pClientSocketWin = reinterpret_cast<SOCKET*>(pClientSocket);
	if( getpeername(*pClientSocketWin, reinterpret_cast<sockaddr*>(&socketAdr), &sizeSocket) == 0 )
	{
		char zPortBuffer[32];
		if( getnameinfo(reinterpret_cast<sockaddr*>(&socketAdr), sizeSocket, pOutHostname, static_cast<DWORD>(HostNameLen), zPortBuffer, sizeof(zPortBuffer), NI_NUMERICSERV) == 0 )
		{
			outPort = atoi(zPortBuffer);
			return true;
		}
	}
	return false;
}

//=================================================================================================
// HAL GET USER SETTING FOLDER
// Request the directory where to the 'shared config' clients should be saved
// Return 'nullptr' to disable this feature
//=================================================================================================
const char* HAL_GetUserSettingFolder()
{
	static char sUserSettingFolder[1024]={};
	if(sUserSettingFolder[0] == 0)
	{
		WCHAR* UserPath;
		HRESULT Ret = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, NULL, &UserPath);
		if( SUCCEEDED(Ret) ){
			sprintf_s(sUserSettingFolder, "%ws\\NetImgui", UserPath); // convert from wchar to char
			DWORD ftyp = GetFileAttributesA(sUserSettingFolder);
			if (ftyp != INVALID_FILE_ATTRIBUTES && (ftyp & FILE_ATTRIBUTE_DIRECTORY) ){
				return sUserSettingFolder;
			}
			else if (ftyp == INVALID_FILE_ATTRIBUTES && CreateDirectoryA(sUserSettingFolder, nullptr) ){
				return sUserSettingFolder;
			}
		}
		sUserSettingFolder[0] = 0;
		return nullptr;
	}
	return sUserSettingFolder;
}

//=================================================================================================
// HAL GET SERVER NAME
// Name sent to the clients on connection, letting them know which user and computer they are on
//=================================================================================================
const char* HAL_GetServerName()
{
	static char sServerName[64]={};
	if(sServerName[0] == 0)
	{
		char userName[32]	= {};
		char hostName[32]	= {};
		DWORD hostNameSize	= sizeof(hostName);
		GetEnvironmentVariableA("USERNAME", userName, sizeof(userName));
		GetComputerNameA(hostName, &hostNameSize);
		sprintf_s(sServerName, "%s@%s", userName, hostName);
	}
	return sServerName;
}

//=================================================================================================
// HAL GET CLIPBOARD UPDATED
// Detect when clipboard had a content change and we should refetch it on the Server and
// forward it to the Clients
//
// Note: We rely on Dear ImGui for Clipboard Get/Set but want to avoid constantly reading then
// converting it to a UTF8 text. If the Server platform doesn't support tracking change,
// return true. If the Server platform doesn't support any clipboard, return false;
//=================================================================================================
bool HAL_GetClipboardUpdated()
{
	static DWORD sClipboardSequence(0);
	DWORD clipboardSequence = GetClipboardSequenceNumber();
	if (sClipboardSequence != clipboardSequence){
		sClipboardSequence = clipboardSequence;
		return true;
	}
	return false;
}

}} // namespace NetImguiServer { namespace App

#endif // _WIN32
