#include "NetImguiServer_App.h"

#if HAL_API_PLATFORM_GLFW_GL3

#include <Private/NetImgui_Shared.h>

//=================================================================================================
// WINDOWS GLFW
// Note: This file currently only has support for Windows application
//		 Most of the HAL functions are in 'NetImguiServer_HAL_Windows.cpp'
#ifdef _WIN32
	extern int main(int, char**);
	#ifndef WIN32_LEAN_AND_MEAN
	#define WIN32_LEAN_AND_MEAN
	#endif

	#include <windows.h>

	// WIN MAIN
	// Main window method expected as as Win32 Application.
	// Original 'main' method used by Dear ImGui sample is intended for a console Application, so we
	// need to provided expected entry point and manually call main.
	int APIENTRY wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow)
	{
		IM_UNUSED(hInstance);
		IM_UNUSED(hPrevInstance);
		IM_UNUSED(lpCmdLine);
		IM_UNUSED(nCmdShow);
		return main(0, nullptr);
	}
#endif // _WIN32
//=================================================================================================

namespace NetImguiServer { namespace App
{

//=================================================================================================
// HAL SHUTDOWN
// Prepare for shutdown of application, with platform specific code
//=================================================================================================
void HAL_Shutdown()
{
}

#ifndef _WIN32
//=================================================================================================
// HAL STARTUP
// Additional initialisation that are platform specific
//=================================================================================================
bool HAL_Startup(const char* CmdLine)
{
	IM_UNUSED(CmdLine);
	return true;
}

//=================================================================================================
// HAL GET SOCKET INFO
// Take a platform specific socket (based on the NetImguiNetworkXXX.cpp implementation) and
// fetch informations about the client IP connected
//=================================================================================================
bool HAL_GetSocketInfo(NetImgui::Internal::Network::SocketInfo* pClientSocket, char* pOutHostname, size_t HostNameLen, int& outPort)
{
	IM_UNUSED(pClientSocket);
	IM_UNUSED(pOutHostname);
	IM_UNUSED(HostNameLen);
	IM_UNUSED(outPort);
	return false;
}

//=================================================================================================
// HAL GET SOCKET ADDRESS
// Numeric address of a client. Each connection has to be accepted by the user when it's unknown
//=================================================================================================
bool HAL_GetSocketAddress(NetImgui::Internal::Network::SocketInfo* , std::string& , bool& outIsThisComputer)
{
	outIsThisComputer = false;
	return false;
}

//=================================================================================================
// HAL IS LOCAL NETWORK
// Return true when the other side of a connection is on this computer, or its local network
// No way of knowing it
//=================================================================================================
bool HAL_IsLocalNetwork(NetImgui::Internal::Network::SocketInfo* )
{
	return false;
}

//=================================================================================================
// HAL GET USER SETTING FOLDER
// Request the directory where to the 'shared config' clients should be saved
// Return 'nullptr' to disable this feature
//=================================================================================================
const char* HAL_GetUserSettingFolder()
{
	return nullptr;
}

//=================================================================================================
// HAL GET SERVER NAME
// Name sent to the clients on connection, letting them know which user and computer they are on
//=================================================================================================
const char* HAL_GetServerName()
{
	return "Server";
}

//=================================================================================================
// HAL IS CLIPBOARD PRIVATE
// No way of knowing it
//=================================================================================================
bool HAL_IsClipboardPrivate()
{
	return false;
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
	// Update Clipboard content every second
	static std::chrono::steady_clock::time_point sLastCheck	= std::chrono::steady_clock::now();
	std::chrono::steady_clock::time_point now				= std::chrono::steady_clock::now();
	if( (now - sLastCheck) > std::chrono::seconds(1) )
	{
		sLastCheck = now;
		return true;
	}
	return false;
}
#endif // !_WIN32

}} // namespace NetImguiServer { namespace App

#endif // HAL_API_PLATFORM_GLFW_GL3
