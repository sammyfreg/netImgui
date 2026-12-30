#include "NetImguiServer_App.h"

#if HAL_API_PLATFORM_WIN32_DX11

#include <Private/NetImgui_Shared.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

// Note: Most of the HAL functions are in 'NetImguiServer_HAL_Windows.cpp'

#include <windows.h>
#include <tchar.h>
#include "imgui.h"
#include "imgui_impl_win32.h"

constexpr char kServerNamedPipe[] = "\\\\.\\pipe\\netImgui";	// Communication piped to receive connection request
constexpr size_t kCommandlineSizeMax = 256;					// Longer commandlines are truncated
HINSTANCE ghInstance;

//=================================================================================================
// NETIMGUI NAMEDPIPE SEND MESSAGE
// Open an inter-process communication channel, detecting another instance of netImgui server
// already running and forwarding any commandline option to it.
//
// return true if there's already an instance running
//-------------------------------------------------------------------------------------------------
//
// Note 1:
//	This is unrelated to communications with NetImgui Clients for Imgui Content. This allows
//	other Windows tools to request a connection between this netImgui server and a netImgui client
//-------------------------------------------------------------------------------------------------
//
// Note 2:
//	This is a good example on how to add code in your own Windows tool, for a establishing a
//	connection between this netImguiServer and a netImgui client.
//=================================================================================================
bool NetImguiNamedPipeMsgSend( const char* cmdline )
{
	IM_UNUSED(cmdline);
#ifndef BUILD_DEBUG //Issue with ASAN
	HANDLE hNamedPipe = CreateFileA(kServerNamedPipe, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (hNamedPipe != INVALID_HANDLE_VALUE)
	{
		// Connected to named pipe, meaning there's already a running copy of netImgui Server
		// Forward commandline options.
		if( cmdline && cmdline[0] != 0 )
			WriteFile(hNamedPipe, cmdline, static_cast<DWORD>(strlen(cmdline) + 1), nullptr, nullptr);
		CloseHandle(hNamedPipe);
		return true;
	}
#endif
	return false;
}

//=================================================================================================
// NETIMGUI NAMEDPIPE RECEIVE MESSAGE
// Receive Client connection information from another running application and
// keep the config to attempt connexion to it later
//=================================================================================================
void NetImguiNamedPipeMsgReceive( HANDLE& hNamedPipe )
{
	char ComPipeBuffer[kCommandlineSizeMax+1];	// Fits the longest message, and a terminating zero
	DWORD cbBytesRead(0);

	// Interprocess NamedPipe not opened for communications yet, create it
	if (hNamedPipe == INVALID_HANDLE_VALUE)
	{
		hNamedPipe = CreateNamedPipeA(kServerNamedPipe,
			PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
			PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT,
			1, 0, sizeof(ComPipeBuffer), 0, nullptr);
	}

	// See if there's new data waiting for us
	if( ReadFile(hNamedPipe, ComPipeBuffer, sizeof(ComPipeBuffer) - 1, &cbBytesRead, nullptr) )
	{
		DWORD cbBytesReadTotal(cbBytesRead);
		// Someone sent something, read entire data stream
		while(	cbBytesReadTotal < sizeof(ComPipeBuffer)-1 &&
				ReadFile(hNamedPipe, &ComPipeBuffer[cbBytesReadTotal], sizeof(ComPipeBuffer) - cbBytesReadTotal - 1, &cbBytesRead, nullptr) )
			cbBytesReadTotal += cbBytesRead;

		ComPipeBuffer[cbBytesReadTotal] = 0;
		NetImguiServer::App::AddTransientClientConfigFromString(ComPipeBuffer);
		CloseHandle(hNamedPipe); // Will recreate the pipe, since it seems only 1 per remote application can exist
		hNamedPipe = INVALID_HANDLE_VALUE;
	}
}

//=================================================================================================
// WIN MAIN
// Main window method expected as as Win32 Application.
// Original 'main' method used by Dear ImGui sample is intended for a console Application, so we
// need to provided expected entry point and manually call main.
//=================================================================================================
extern int main(int, char**);
int APIENTRY wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow)
{
	UNREFERENCED_PARAMETER(hInstance);
	UNREFERENCED_PARAMETER(hPrevInstance);
	UNREFERENCED_PARAMETER(lpCmdLine);
	UNREFERENCED_PARAMETER(nCmdShow);

	//---------------------------------------------------------------------------------------------
	// Detect if there's another instance of the netImgui application running
	// (We only want 1 running instance, thus we forward the commandline options and close this one)
	//---------------------------------------------------------------------------------------------
	char commandline[kCommandlineSizeMax] = {};
	HANDLE hInterProcessPipe(INVALID_HANDLE_VALUE);
	wcstombs_s(nullptr, commandline, sizeof(commandline), lpCmdLine, _TRUNCATE); // Without it, a too long commandline is treated as a fatal error
	if( NetImguiNamedPipeMsgSend(commandline) )
		return false;

	// Call original 'main' method
	int returnVal = main(0, nullptr);

	CloseHandle(hInterProcessPipe);

	return returnVal;
}

namespace NetImguiServer { namespace App
{

//=================================================================================================
// HAL SHUTDOWN
// Prepare for shutdown of application, with platform specific code
//=================================================================================================
void HAL_Shutdown()
{
}
}} // namespace NetImguiServer { namespace App

#endif // HAL_API_PLATFORM_WIN32_DX11
