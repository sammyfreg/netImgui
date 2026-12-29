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
#include <vector>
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
// HAL GET SOCKET ADDRESS
// Unlike the host name of 'HAL_GetSocketInfo', the numeric address can't be picked by the client
//=================================================================================================
bool HAL_GetSocketAddress(NetImgui::Internal::Network::SocketInfo* pClientSocket, std::string& outAddress, bool& outIsThisComputer)
{
	const SOCKET clientSocket	= *reinterpret_cast<SOCKET*>(pClientSocket);
	sockaddr_storage remote		= {};
	sockaddr_storage local		= {};
	int remoteSize(sizeof(remote)), localSize(sizeof(local));
	char zAddress[NI_MAXHOST]	= {};
	outIsThisComputer			= false;
	if( getpeername(clientSocket, reinterpret_cast<sockaddr*>(&remote), &remoteSize) != 0 ||
		getsockname(clientSocket, reinterpret_cast<sockaddr*>(&local), &localSize) != 0 ||
		getnameinfo(reinterpret_cast<sockaddr*>(&remote), remoteSize, zAddress, sizeof(zAddress), nullptr, 0, NI_NUMERICHOST) != 0 )
	{
		return false;
	}
	outAddress = zAddress;

	// Loopback, or same address on both sides
	if( remote.ss_family == AF_INET && local.ss_family == AF_INET )
	{
		const in_addr& ip	= reinterpret_cast<const sockaddr_in&>(remote).sin_addr;
		outIsThisComputer	= reinterpret_cast<const uint8_t*>(&ip)[0] == 127 || memcmp(&ip, &reinterpret_cast<const sockaddr_in&>(local).sin_addr, sizeof(ip)) == 0;
	}
	else if( remote.ss_family == AF_INET6 && local.ss_family == AF_INET6 )
	{
		const in6_addr& ip	= reinterpret_cast<const sockaddr_in6&>(remote).sin6_addr;
		outIsThisComputer	= IN6_IS_ADDR_LOOPBACK(&ip) || memcmp(&ip, &reinterpret_cast<const sockaddr_in6&>(local).sin6_addr, sizeof(ip)) == 0;
	}
	return true;
}

//=================================================================================================
// Tell if an address belongs to this computer or its local network.
// 'local' is the address of this computer that the connection is using
//=================================================================================================
static bool IsLocalAddress(const sockaddr_storage& remote, const sockaddr_storage& local)
{
	auto isLocalIPv4 = [](const uint8_t* ip)
	{
		return	ip[0] == 127 || ip[0] == 10 ||							// Loopback, 10.0.0.0/8
				(ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||			// 172.16.0.0/12
				(ip[0] == 192 && ip[1] == 168) ||						// 192.168.0.0/16
				(ip[0] == 169 && ip[1] == 254);							// Link-local
	};

	if( remote.ss_family == AF_INET )
	{
		const in_addr& ip		= reinterpret_cast<const sockaddr_in&>(remote).sin_addr;
		const bool bSameIP		= local.ss_family == AF_INET && memcmp(&ip, &reinterpret_cast<const sockaddr_in&>(local).sin_addr, sizeof(ip)) == 0;
		return bSameIP || isLocalIPv4(reinterpret_cast<const uint8_t*>(&ip));
	}
	if( remote.ss_family == AF_INET6 )
	{
		const in6_addr& ip		= reinterpret_cast<const sockaddr_in6&>(remote).sin6_addr;
		const uint8_t* pBytes	= reinterpret_cast<const uint8_t*>(&ip);
		if( IN6_IS_ADDR_V4MAPPED(&ip) ){
			return isLocalIPv4(&pBytes[12]);
		}
		// Computers of a local network often use public IPv6 addresses, all starting with the same 64 bits
		const bool bSameSubnet	= local.ss_family == AF_INET6 && memcmp(&ip, &reinterpret_cast<const sockaddr_in6&>(local).sin6_addr, 8) == 0;
		const bool bPrivate		= (pBytes[0] & 0xFE) == 0xFC;		// fc00::/7
		return IN6_IS_ADDR_LOOPBACK(&ip) || IN6_IS_ADDR_LINKLOCAL(&ip) || bPrivate || (bSameSubnet && !IN6_IS_ADDR_UNSPECIFIED(&ip));
	}
	return false;
}

//=================================================================================================
// HAL IS LOCAL NETWORK
// Return true when the other side of a connection is on this computer, or its local network
//=================================================================================================
bool HAL_IsLocalNetwork(NetImgui::Internal::Network::SocketInfo* pClientSocket)
{
	const SOCKET clientSocket	= *reinterpret_cast<SOCKET*>(pClientSocket);
	sockaddr_storage remote		= {};
	sockaddr_storage local		= {};
	int remoteSize(sizeof(remote)), localSize(sizeof(local));
	return	getpeername(clientSocket, reinterpret_cast<sockaddr*>(&remote), &remoteSize) == 0 &&
			getsockname(clientSocket, reinterpret_cast<sockaddr*>(&local), &localSize) == 0 &&
			IsLocalAddress(remote, local);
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

//=================================================================================================
// HAL IS CLIPBOARD PRIVATE
// Password managers mark their content with these formats, documented by Microsoft for the clipboard
// history (except for 'Clipboard Viewer Ignore', an older convention)
//=================================================================================================
bool HAL_IsClipboardPrivate()
{
	static const UINT sFormatExclude	= RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
	static const UINT sFormatIgnore		= RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
	static const UINT sFormatHistory	= RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
	if( IsClipboardFormatAvailable(sFormatExclude) || IsClipboardFormatAvailable(sFormatIgnore) ){
		return true;
	}

	bool bPrivate(false);
	if( IsClipboardFormatAvailable(sFormatHistory) )
	{
		bPrivate = true; // Unless proven otherwise
		if( OpenClipboard(nullptr) )
		{
			const HANDLE hData		= GetClipboardData(sFormatHistory);
			const DWORD* pAllowed	= hData && GlobalSize(hData) >= sizeof(DWORD) ? reinterpret_cast<const DWORD*>(GlobalLock(hData)) : nullptr;
			if( pAllowed ){
				bPrivate = *pAllowed == 0;
				GlobalUnlock(hData);
			}
			CloseClipboard();
		}
	}
	return bPrivate;
}

#if SERVER_SENDFILE_ENABLED
//=================================================================================================
// Conversion between the Server texts (UTF8) and Windows ones (UTF16)
//=================================================================================================
static std::wstring ConvertToWide(const char* text)
{
	const int charCount = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);	// Includes the null terminator
	std::wstring output(static_cast<size_t>(charCount > 0 ? charCount : 1), 0);
	MultiByteToWideChar(CP_UTF8, 0, text, -1, &output[0], charCount);
	output.pop_back();
	return output;
}

static std::string ConvertToUTF8(const wchar_t* text)
{
	const int byteCount = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	std::string output(static_cast<size_t>(byteCount > 0 ? byteCount : 1), 0);
	WideCharToMultiByte(CP_UTF8, 0, text, -1, &output[0], byteCount, nullptr, nullptr);
	output.pop_back();
	return output;
}

//=================================================================================================
// Creates missing folders, and removes the ones that are still empty once done with them
//=================================================================================================
class FolderCreator
{
public:
	FolderCreator()									= default;
	FolderCreator(const FolderCreator&)				= delete;
	FolderCreator& operator=(const FolderCreator&)	= delete;
	~FolderCreator()
	{
		for(size_t i(mCreated.size()); i > 0; --i){
			RemoveDirectoryW(mCreated[i-1].c_str()); // Does nothing when the folder isn't empty
		}
	}

	// Create a folder and its missing parents
	bool Create(const std::wstring& path)
	{
		const DWORD attributes = GetFileAttributesW(path.c_str());
		if( attributes != INVALID_FILE_ATTRIBUTES ){
			return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		}
		const size_t parentEnd = path.find_last_of(L'\\');
		if( parentEnd == std::wstring::npos || parentEnd < 2 || !Create(path.substr(0, parentEnd)) || !CreateDirectoryW(path.c_str(), nullptr) ){
			return false;
		}
		mCreated.push_back(path);
		return true;
	}

private:
	std::vector<std::wstring> mCreated; // Parents first
};

//=================================================================================================
// Default folder of a file received from a client.
// Exists long enough to be displayed by the file dialog, 'HAL_SaveFile' creates it again when needed.
// Nothing stays on the computer when the user cancels, or picks another folder
//=================================================================================================
class ReceiveFolder : private FolderCreator
{
public:
	ReceiveFolder(const char* receiveFolder, const char* clientFolder)
	{
		mPath = GetFullPath(receiveFolder);
		if( !Create(mPath) )
		{
			// Can't write next to the Server executable (when in 'Program Files') or invalid setting
			PWSTR pDownloads = nullptr;
			mPath = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &pDownloads)) ? pDownloads : L"";
			CoTaskMemFree(pDownloads);
		}

		// Stops at the first folder that can't be used
		const std::wstring relative = ConvertToWide(clientFolder);
		for(size_t start(0), end(0); !mPath.empty() && start < relative.size(); start = end+1)
		{
			end							= relative.find_first_of(L"/\\", start);
			end							= end == std::wstring::npos ? relative.size() : end;
			const std::wstring name		= relative.substr(start, end-start);
			if( name.empty() || name == L"." ){
				continue;
			}
			if( !Create(mPath + L"\\" + name) ){
				break;
			}
			mPath						+= L"\\" + name;
		}
	}

	const std::wstring& GetPath()const { return mPath; }

private:
	// Paths that are not absolute are relative to the Server executable
	static std::wstring GetFullPath(const char* folder)
	{
		std::wstring path			= ConvertToWide(folder);
		const bool bIsSlash0		= path.size() > 0 && (path[0] == L'\\' || path[0] == L'/');
		const bool bIsSlash1		= path.size() > 1 && (path[1] == L'\\' || path[1] == L'/');
		const bool bIsSlash2		= path.size() > 2 && (path[2] == L'\\' || path[2] == L'/');
		if( !(bIsSlash0 && bIsSlash1) && !(bIsSlash2 && path[1] == L':') )
		{
			std::wstring exePath(kPathMax, 0);
			exePath.resize(GetModuleFileNameW(nullptr, &exePath[0], kPathMax));
			const size_t folderEnd	= exePath.find_last_of(L'\\');
			path					= exePath.substr(0, folderEnd == std::wstring::npos ? 0 : folderEnd) + L"\\" + path;
		}

		std::wstring fullPath(kPathMax, 0);
		const DWORD length			= GetFullPathNameW(path.c_str(), kPathMax, &fullPath[0], nullptr);
		fullPath.resize(length < kPathMax ? length : 0);
		while( fullPath.size() > 3 && fullPath.back() == L'\\' ){ // Keep the one of 'C:\'
			fullPath.pop_back();
		}
		return fullPath;
	}

	static constexpr DWORD		kPathMax = 32768;	// Longest path supported by Windows
	std::wstring				mPath;
};

//=================================================================================================
// HAL CONFIRM WARNING
// Ask the user to confirm something risky. 'No' is the default, so pressing 'Enter' is always safe
//=================================================================================================
bool HAL_ConfirmWarning(const char* title, const char* message)
{
	const HWND hwnd = reinterpret_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
	return MessageBoxW(hwnd, ConvertToWide(message).c_str(), ConvertToWide(title).c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

//=================================================================================================
// HAL SELECT SAVE FILE
// Native file dialog asking the user where to save a file received from a client.
// Returns false when the user canceled, and nothing must be saved.
//=================================================================================================
bool HAL_SelectSaveFile(const char* title, const char* receiveFolder, const char* clientFolder, const char* defaultFilename, std::string& outPath)
{
	bool bSelected(false);
	const HWND hwnd				= reinterpret_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
	const HRESULT comResult		= CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	IFileSaveDialog* pDialog	= nullptr;
	if( SUCCEEDED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDialog))) )
	{
		// - Current directory must not change, it is where the Server config files are
		// - Only filter is 'All Files', so Windows never hides or adds a file extension
		const COMDLG_FILTERSPEC filter = {L"All Files", L"*.*"};
		FILEOPENDIALOGOPTIONS options(0);
		pDialog->GetOptions(&options);
		pDialog->SetOptions(options | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT);
		pDialog->SetFileTypes(1, &filter);
		pDialog->SetTitle(ConvertToWide(title).c_str());
		pDialog->SetFileName(ConvertToWide(defaultFilename).c_str());

		IShellItem* pFolder = nullptr;
		const ReceiveFolder folder(receiveFolder, clientFolder);
		if( SUCCEEDED(SHCreateItemFromParsingName(folder.GetPath().c_str(), nullptr, IID_PPV_ARGS(&pFolder))) ){
			pDialog->SetFolder(pFolder);
			pFolder->Release();
		}

		// A dialog isn't visible when its parent window is minimized
		if( hwnd && IsIconic(hwnd) ){
			ShowWindow(hwnd, SW_RESTORE);
		}

		IShellItem* pResult = nullptr;
		if( SUCCEEDED(pDialog->Show(hwnd)) && SUCCEEDED(pDialog->GetResult(&pResult)) )
		{
			PWSTR pPath = nullptr;
			if( SUCCEEDED(pResult->GetDisplayName(SIGDN_FILESYSPATH, &pPath)) ){
				outPath		= ConvertToUTF8(pPath);
				bSelected	= !outPath.empty();
				CoTaskMemFree(pPath);
			}
			pResult->Release();
		}
		pDialog->Release();
	}

	if( SUCCEEDED(comResult) ){
		CoUninitialize();
	}
	return bSelected;
}

//=================================================================================================
// Text describing a Windows error code
//=================================================================================================
static std::string GetErrorText(DWORD error)
{
	wchar_t zMessage[512]	= {};
	DWORD length			= FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, zMessage, ARRAYSIZE(zMessage), nullptr);
	while( length > 0 && (zMessage[length-1] == L'\r' || zMessage[length-1] == L'\n' || zMessage[length-1] == L' ') ){
		zMessage[--length]	= 0;
	}
	return (length > 0 ? ConvertToUTF8(zMessage) : std::string("Unknown error")) + " (code " + std::to_string(error) + ")";
}

//=================================================================================================
// HAL SAVE FILE
// Write a file received from a client, at the location selected by the user
//=================================================================================================
bool HAL_SaveFile(const char* path, const uint8_t* pData, uint64_t dataSize, std::string& outError)
{
	const std::wstring widePath	= ConvertToWide(path);
	const size_t folderEnd		= widePath.find_last_of(L'\\');
	FolderCreator folderCreator;	// The default folder was removed after the file dialog, when it was empty
	folderCreator.Create(widePath.substr(0, folderEnd == std::wstring::npos ? 0 : folderEnd));
	const HANDLE hFile			= CreateFileW(widePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if( hFile == INVALID_HANDLE_VALUE ){
		outError = GetErrorText(GetLastError());
		return false;
	}

	bool bSuccess(true);
	for(uint64_t written(0); bSuccess && written < dataSize;)
	{
		constexpr uint64_t kWriteSizeMax	= 16*1024*1024;
		const uint64_t remaining			= dataSize - written;
		DWORD writtenNow(0);
		bSuccess							= WriteFile(hFile, pData + written, static_cast<DWORD>(remaining < kWriteSizeMax ? remaining : kWriteSizeMax), &writtenNow, nullptr) && writtenNow > 0;
		written								+= writtenNow;
	}
	if( !bSuccess ){
		outError = GetErrorText(GetLastError());
	}
	CloseHandle(hFile);
	if( !bSuccess ){
		DeleteFileW(widePath.c_str()); // Don't leave an incomplete file
		return false;
	}

	// Mark the file as coming from another computer, same as web browsers do, so Windows warns the
	// user before running it. Not supported by every file system, ignore errors
	const HANDLE hZone = CreateFileW((widePath + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if( hZone != INVALID_HANDLE_VALUE )
	{
		constexpr char kZoneInternet[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
		DWORD writtenNow(0);
		WriteFile(hZone, kZoneInternet, sizeof(kZoneInternet)-1, &writtenNow, nullptr);
		CloseHandle(hZone);
	}
	return true;
}
#endif // SERVER_SENDFILE_ENABLED

}} // namespace NetImguiServer { namespace App

#endif // _WIN32
