//=================================================================================================
// SERVER UNIT TEST
//-------------------------------------------------------------------------------------------------
// Runs the real NetImgui Server code (network, clients, config, UI) against a small fake client,
// over loopback. See 'Common\UnitTest.h' for how to run the tests and add new ones.
// The 'EndToEnd' tests use the real client code instead, in the same process.
//
// Only these parts of the server are replaced:
//	- Rendering:		Does nothing, no GPU needed
//	- Settings folder:	Temporary folder, to never modify the settings of a real server
//	- Clipboard:		Local to this program, to never modify the user clipboard
//	- File dialogs:		Answered by the test, without showing them
//	- Listening:		Only on loopback, to not trigger a Windows Firewall prompt
//=================================================================================================

#undef NDEBUG	// Dear ImGui and NetImgui asserts are part of what is tested, even in Release

#include "../Common/LoopbackOnly.h"

#define NETIMGUI_IMPLEMENTATION
#include <NetImgui_Api.h>
#include "NetImguiServer_App.h"
#include "NetImguiServer_Config.h"
#include "NetImguiServer_Network.h"
#include "NetImguiServer_RemoteClient.h"
#include "NetImguiServer_UI.h"
#include "../Common/ClientProgram.h"
#include "FakeClient.h"
#include <direct.h>
#include <fstream>
#include <iterator>
#include <vector>

// Use the real Win32 code of the server, except for the functions replaced below
#define HAL_Startup					HAL_Startup_Unused
#define HAL_GetUserSettingFolder	HAL_GetUserSettingFolder_Unused
#define HAL_GetClipboardUpdated		HAL_GetClipboardUpdated_Unused
#define HAL_IsClipboardPrivate		HAL_IsClipboardPrivate_Unused
#define HAL_GetSocketAddress		HAL_GetSocketAddress_Real
#define HAL_SelectSaveFile			HAL_SelectSaveFile_Unused
#define HAL_ConfirmWarning			HAL_ConfirmWarning_Unused
#include "NetImguiServer_HAL_Windows.cpp"
#include "Win32DX11/NetImguiServer_HAL_win32.cpp"
#undef HAL_Startup
#undef HAL_GetUserSettingFolder
#undef HAL_GetClipboardUpdated
#undef HAL_IsClipboardPrivate
#undef HAL_GetSocketAddress
#undef HAL_SelectSaveFile
#undef HAL_ConfirmWarning

//=================================================================================================
// Replacement for platform specific functions of the server
//=================================================================================================
namespace NetImguiTest
{
	static std::string	gFolder;
	static std::string	gClipboard;						// Clipboard content on the server
	static bool			gbClipboardUpdated = false;		// Set to true after modifying 'gClipboard' directly
	static bool			gbClipboardPrivate = false;		// Content comes from a password manager
	static std::string	gRemoteAddress;					// Address of the next clients, when not on this computer
	static std::mutex	gRemoteAddressLock;

	// Last file dialog shown to the user
	struct SaveDialog
	{
		std::string	mTitle;
		std::string	mReceiveFolder;
		std::string	mFolder;
		std::string	mFilename;
		int			mCount			= 0;
		int			mWarningCount	= 0;
		bool		mbAccept		= true;					// Answer of the user to the file dialog
		bool		mbAcceptWarning	= false;				// Answer of the user to the warning about a risky file
		std::string	mSavedName		= "Saved.bin";			// Name picked by the user
	};
	static SaveDialog	gSaveDialog;
}

namespace NetImguiServer { namespace App
{

extern ImVector<ServerTexture*> gServerTextures;

bool HAL_Startup(const char*)
{
	return true;
}

const char* HAL_GetUserSettingFolder()
{
	static std::string sFolder;
	sFolder = NetImguiTest::gFolder + "\\Shared";
	return sFolder.c_str();
}

bool HAL_GetClipboardUpdated()
{
	const bool bUpdated					= NetImguiTest::gbClipboardUpdated;
	NetImguiTest::gbClipboardUpdated	= false;
	return bUpdated;
}

bool HAL_IsClipboardPrivate()
{
	return NetImguiTest::gbClipboardPrivate;
}

bool HAL_GetSocketAddress(NetImgui::Internal::Network::SocketInfo* pClientSocket, std::string& outAddress, bool& outIsThisComputer)
{
	const bool bSuccess = HAL_GetSocketAddress_Real(pClientSocket, outAddress, outIsThisComputer);
	std::lock_guard<std::mutex> guard(NetImguiTest::gRemoteAddressLock);
	if( !NetImguiTest::gRemoteAddress.empty() ){
		outAddress			= NetImguiTest::gRemoteAddress;
		outIsThisComputer	= false;
	}
	return bSuccess;
}

#if SERVER_SENDFILE_ENABLED
bool HAL_SelectSaveFile(const char* title, const char* receiveFolder, const char* clientFolder, const char* defaultFilename, std::string& outPath)
{
	NetImguiTest::gSaveDialog.mTitle	= title;
	NetImguiTest::gSaveDialog.mReceiveFolder = receiveFolder;
	NetImguiTest::gSaveDialog.mFolder	= clientFolder;
	NetImguiTest::gSaveDialog.mFilename	= defaultFilename;
	NetImguiTest::gSaveDialog.mCount++;
	outPath								= NetImguiTest::gFolder + "\\" + NetImguiTest::gSaveDialog.mSavedName;
	return NetImguiTest::gSaveDialog.mbAccept;
}

bool HAL_ConfirmWarning(const char*, const char*)
{
	NetImguiTest::gSaveDialog.mWarningCount++;
	return NetImguiTest::gSaveDialog.mbAcceptWarning;
}
#endif

// Texture handling normally done by the renderer backend
void HAL_RenderDrawData(ImDrawData* pDrawData)
{
	static ImTextureID sNextID = 1;
	for(ImTextureData* pTexture : *pDrawData->Textures)
	{
		if( pTexture->Status == ImTextureStatus_WantCreate ){
			pTexture->SetTexID(sNextID++);
			pTexture->SetStatus(ImTextureStatus_OK);
		}
		else if( pTexture->Status == ImTextureStatus_WantUpdates ){
			pTexture->SetStatus(ImTextureStatus_OK);
		}
		else if( pTexture->Status == ImTextureStatus_WantDestroy && pTexture->UnusedFrames > 0 ){
			pTexture->SetTexID(ImTextureID_Invalid);
			pTexture->SetStatus(ImTextureStatus_Destroyed);
		}
	}
}

void HAL_RenderDrawData(RemoteClient::Client&, ImDrawData*)
{
}

bool HAL_CreateRenderTarget(uint16_t width, uint16_t height, void*& pOutRT, ImTextureData& outTexture)
{
	static int sRenderTarget	= 0;
	outTexture					= ImTextureData();
	outTexture.Format			= ImTextureFormat_RGBA32;
	outTexture.BytesPerPixel	= 4;
	outTexture.Width			= width;
	outTexture.Height			= height;
	outTexture.SetTexID(1000000);
	outTexture.SetStatus(ImTextureStatus_OK);
	pOutRT						= &sRenderTarget;
	return true;
}

void HAL_DestroyRenderTarget(void*& pOutRT, ImTextureData& outTexture)
{
	if( pOutRT )
	{
		outTexture.SetTexID(ImTextureID_Invalid);
		outTexture.SetStatus(ImTextureStatus_Destroyed);
		pOutRT = nullptr;
	}
}

}} // namespace NetImguiServer::App

namespace NetImguiTest
{

namespace App		= NetImguiServer::App;
namespace Config	= NetImguiServer::Config;
using ServerClient	= NetImguiServer::RemoteClient::Client;

//=================================================================================================
// Every files used by the server are in a temporary folder, deleted at the end of the test
//=================================================================================================
void FolderCleanup()
{
	const char* files[] = {"netImgui.cfg", "netImgui_2.cfg", "Background.png", "Saved.bin", "Saved.EXE", "Shared\\netImgui.cfg"};
	for(const char* file : files)
	{
		const std::string path = gFolder + "\\" + file;
		SetFileAttributesA(path.c_str(), FILE_ATTRIBUTE_NORMAL);
		DeleteFileA(path.c_str());
	}
	(void)_chdir("..");
	RemoveDirectoryA((gFolder + "\\Shared").c_str());
	RemoveDirectoryA(gFolder.c_str());
}

void FolderStartup()
{
	char tempFolder[MAX_PATH]	= {};
	REQUIRE(GetTempPathA(sizeof(tempFolder), tempFolder) != 0);
	gFolder						= std::string(tempFolder) + "NetImguiServerUnitTest_" + std::to_string(GetCurrentProcessId());
	REQUIRE(CreateDirectoryA(gFolder.c_str(), nullptr));
	gpTestCleanup				= FolderCleanup;
	REQUIRE(CreateDirectoryA((gFolder + "\\Shared").c_str(), nullptr));
	REQUIRE(_chdir(gFolder.c_str()) == 0);
}

std::string FileRead(const char* filename)
{
	std::ifstream file(filename, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

//=================================================================================================
// Setup of the server
//=================================================================================================
void ContextStartup()
{
	ImGui::CreateContext();
	ImGuiIO& io					= ImGui::GetIO();
	ImGuiPlatformIO& platformIO	= ImGui::GetPlatformIO();
	io.IniFilename				= nullptr;
	io.DisplaySize				= ImVec2(1280.f, 800.f);
	io.ConfigFlags				|= ImGuiConfigFlags_DockingEnable;
	io.BackendFlags				|= ImGuiBackendFlags_RendererHasTextures;
	platformIO.Platform_GetClipboardTextFn = [](ImGuiContext*)->const char* { return gClipboard.c_str(); };
	platformIO.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text){ gClipboard = text; };
}

// Note: 'FolderStartup' must have been called first
void ServerStartup()
{
	REQUIRE(Network::Startup());
	ContextStartup();
	Config::Server::sPort = GetFreePort();
	REQUIRE(App::Startup(""));
	REQUIRE(WaitUntil([](){ return NetImguiServer::Network::IsWaitingForConnection(); }));
}

void ServerShutdown()
{
	App::Shutdown();
	Network::Shutdown();
}

//=================================================================================================
// Same steps as the main loop of the server application
//=================================================================================================
void ServerFrame()
{
	App::UpdateClientDraw();
	ImGui::NewFrame();
	NetImguiServer::UI::DrawImguiContent();
	ImGui::Render();
	App::HAL_RenderDrawData(ImGui::GetDrawData());
}

// Keep the server running until the condition is true
template <typename TCondition>
bool ServerWaitUntil(TCondition condition, int timeoutMs = 5000)
{
	return WaitUntil([&](){ ServerFrame(); return condition(); }, timeoutMs);
}

// The first client connected always uses the first entry
ServerClient& GetServerClient()
{
	return ServerClient::Get(0);
}

void ConnectClient(FakeClient& client)
{
	REQUIRE(client.Connect(Config::Server::sPort));
	REQUIRE(WaitUntil([](){ return GetServerClient().mbIsConnected; }));
}

void DisconnectClient(FakeClient& client)
{
	client.CloseConnection();
	REQUIRE(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
}

void ServerRunFrames(int count)
{
	for(int i(0); i<count; ++i){
		ServerFrame();
	}
}

// Color of the last frame ready to be displayed (0 when there's none)
uint32_t GetFrameColor(uint32_t clientIndex = 0)
{
	const ImDrawData* pDrawData = ServerClient::Get(clientIndex).mpImguiDrawData;
	return pDrawData && pDrawData->TotalVtxCount > 0 ? pDrawData->CmdLists[0]->VtxBuffer[0].col : 0;
}

constexpr uint32_t kColorA	= 0xFF112233;
constexpr uint32_t kColorB	= 0xFF445566;
constexpr uint32_t kColorC	= 0xFF778899;

//=================================================================================================
// TESTS : General behavior
//=================================================================================================
void Test_Connect()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	CHECK(strcmp(client.mServerVersion.mClientName, App::HAL_GetServerName()) == 0);
	CHECK(client.mServerVersion.mVersion == Internal::CmdVersion::eVersion::_current);
	CHECK(strcmp(GetServerClient().mInfoName, "FakeClient") == 0);
	CHECK(client.mServerVersion.mFileSizeMaxMB == (SERVER_SENDFILE_ENABLED ? NETIMGUI_SENDFILE_SIZE_MAX_MB : 0));

	// Client gets asked to draw something, with the available size
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputCount > 1; }));
	CHECK(client.mInput.mScreenSize[0] > 0 && client.mInput.mScreenSize[0] <= 1280);
	CHECK(client.mInput.mScreenSize[1] > 0 && client.mInput.mScreenSize[1] <= 800);

	REQUIRE(client.SendName("Renamed"));
	CHECK(ServerWaitUntil([](){ return strcmp(GetServerClient().mInfoName, "Renamed") == 0; }));
	ServerShutdown();
}

void Test_Reconnect()
{
	FolderStartup();
	ServerStartup();
	for(int i(0); i<3; ++i)
	{
		FakeClient client;
		ConnectClient(client);
		REQUIRE(client.SendFrame(kColorA));
		CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
		DisconnectClient(client);
		CHECK(!GetServerClient().mbIsConnected);
	}
	ServerShutdown();
}

void Test_WrongVersion()
{
	FakeClient clientOld, clientValid;
	FolderStartup();
	ServerStartup();
	clientOld.mVersion.mVersion = Internal::CmdVersion::eVersion::Initial;
	REQUIRE(clientOld.Connect(Config::Server::sPort));
	CHECK(ServerWaitUntil([&](){ clientOld.Update(); return !clientOld.IsConnected(); }));
	CHECK(!GetServerClient().mbIsConnected);
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
	ConnectClient(clientValid);
	ServerShutdown();
}

void Test_Frame()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));

	const ImDrawData* pDrawData	= GetServerClient().mpImguiDrawData;
	const ImDrawList* pDrawList	= pDrawData->CmdLists[0];
	CHECK(pDrawData->DisplaySize.x == 200.f && pDrawData->DisplaySize.y == 100.f);
	CHECK(pDrawList->CmdBuffer.Size == 1 && pDrawList->CmdBuffer[0].ElemCount == 3);
	CHECK(pDrawList->CmdBuffer[0].ClipRect.z == 200.f && pDrawList->CmdBuffer[0].ClipRect.w == 100.f);
	CHECK(pDrawList->IdxBuffer.Size == 3 && pDrawList->VtxBuffer.Size == 3);
	for(int i(0); i<3; ++i)
	{
		CHECK(pDrawList->IdxBuffer[i] == static_cast<ImDrawIdx>(i));
		CHECK(pDrawList->VtxBuffer[i].pos.x == 10.f + 20.f*static_cast<float>(i));
		CHECK(pDrawList->VtxBuffer[i].pos.y == 30.f);
		CHECK(pDrawList->VtxBuffer[i].col == kColorA);
	}

	REQUIRE(client.SendFrame(kColorB));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorB; }));
	ServerShutdown();
}

void Test_Compression()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(client.SendFrame(kColorB, 0, true));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorB; }));

	// Compressed frame following one that server never received: must be ignored,
	// and the server must ask for an uncompressed one
	client.Update();
	const uint32_t skipCount = client.mInputCountSkip;
	client.mFrameIndex++;
	REQUIRE(client.SendFrame(kColorC, 0, true));
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputCountSkip > skipCount; }));
	CHECK(GetFrameColor() == kColorB);

	REQUIRE(client.SendFrame(kColorC));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorC; }));
	ServerShutdown();
}

void Test_Texture()
{
	constexpr uint64_t kTexID(1001);
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	ServerFrame();
	const int textureCount	= App::gServerTextures.Size;
	auto findTexture		= [&]()->App::ServerTexture*
	{
		auto it = GetServerClient().mTextureTable.find(kTexID);
		return it != GetServerClient().mTextureTable.end() ? it->second : nullptr;
	};
	auto getPixel			= [&](int x, int y){ return *reinterpret_cast<const uint32_t*>(findTexture()->mTexData.GetPixelsAt(x, y)); };

	// Create
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Create, kColorA, 8));
	CHECK(ServerWaitUntil([&](){ return findTexture() && findTexture()->mTexData.Status == ImTextureStatus_OK; }));
	CHECK(findTexture()->mTexData.Width == 8 && findTexture()->mTexData.Height == 8);
	CHECK(getPixel(0, 0) == kColorA && getPixel(7, 7) == kColorA);

	// Partial update
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Update, kColorB, 2, 3));
	CHECK(ServerWaitUntil([&](){ return getPixel(3, 3) == kColorB; }));
	CHECK(getPixel(4, 4) == kColorB);
	CHECK(getPixel(2, 2) == kColorA && getPixel(5, 5) == kColorA);

	// Regions are forgotten once the backend has processed them
	CHECK(ServerWaitUntil([&](){
		const ImTextureData& texData = findTexture()->mTexData;
		return texData.Status == ImTextureStatus_OK && texData.Updates.Size == 0 && texData.UpdateRect.w == 0 && texData.UpdateRect.h == 0;
	}));

	// Use
	REQUIRE(client.SendFrame(kColorA, kTexID));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(GetServerClient().mpImguiDrawData->CmdLists[0]->CmdBuffer[0].TexRef._TexData == &findTexture()->mTexData);

	// Destroy, with the resource kept until a new frame stops using it
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Destroy, 0, 0));
	CHECK(ServerWaitUntil([&](){ return findTexture() == nullptr; }));
	REQUIRE(client.SendFrame(kColorB));
	CHECK(ServerWaitUntil([&](){ return App::gServerTextures.Size == textureCount; }));

	// Alpha8 textures are converted to white RGBA32 pixels, on creation and partial update
	constexpr uint32_t kAlphaA	= 0x40;
	constexpr uint32_t kAlphaB	= 0x80;
	constexpr uint32_t kWhiteA	= (~IM_COL32_A_MASK) | (kAlphaA << IM_COL32_A_SHIFT);
	constexpr uint32_t kWhiteB	= (~IM_COL32_A_MASK) | (kAlphaB << IM_COL32_A_SHIFT);
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Create, kAlphaA, 8, 0, NetImgui::eTexFormat::kTexFmtA8));
	CHECK(ServerWaitUntil([&](){ return findTexture() && findTexture()->mTexData.Status == ImTextureStatus_OK; }));
	CHECK(getPixel(0, 0) == kWhiteA && getPixel(7, 7) == kWhiteA);
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Update, kAlphaB, 2, 3, NetImgui::eTexFormat::kTexFmtA8));
	CHECK(ServerWaitUntil([&](){ return getPixel(3, 3) == kWhiteB; }));
	for(int y(0); y<8; ++y){
		for(int x(0); x<8; ++x){
			const bool isUpdated = x >= 3 && x < 5 && y >= 3 && y < 5;
			CHECK(getPixel(x, y) == (isUpdated ? kWhiteB : kWhiteA));
		}
	}

	// Textures too large for the graphics API are refused, without disconnecting the client
	constexpr uint64_t kTexWideID(1002), kTexTallID(1003), kTexMaxID(1004);
	REQUIRE(client.SendTexture(kTexWideID, Internal::CmdTexture::eType::Create, kColorA, 20000, 0, NetImgui::eTexFormat::kTexFmtRGBA8, 1));
	REQUIRE(client.SendTexture(kTexTallID, Internal::CmdTexture::eType::Create, kColorA, 1, 0, NetImgui::eTexFormat::kTexFmtRGBA8, 16385));
	REQUIRE(client.SendTexture(kTexMaxID, Internal::CmdTexture::eType::Create, kColorA, 16384, 0, NetImgui::eTexFormat::kTexFmtRGBA8, 1));
	CHECK(ServerWaitUntil([&](){ return GetServerClient().mTextureTable.count(kTexMaxID) == 1; }));
	CHECK(GetServerClient().mTextureTable.count(kTexWideID) == 0);
	CHECK(GetServerClient().mTextureTable.count(kTexTallID) == 0);
	ServerShutdown();
}

// Client using BGRA colors, converted by the server
constexpr uint32_t kColorA_BGRA = 0xFF332211;
void SetClientBGRA(FakeClient& client)
{
	client.mVersion.mRGBA32_R_Shift = IM_COL32_B_SHIFT;
	client.mVersion.mRGBA32_B_Shift = IM_COL32_R_SHIFT;
}

void Test_ColorFormat()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	SetClientBGRA(client);
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA_BGRA; }));

	// Texture pixels are converted too
	constexpr uint64_t kTexID(1001);
	auto findTexture = [&]()->App::ServerTexture*
	{
		auto it = GetServerClient().mTextureTable.find(kTexID);
		return it != GetServerClient().mTextureTable.end() ? it->second : nullptr;
	};
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Create, kColorA, 8));
	CHECK(ServerWaitUntil([&](){ return findTexture() && findTexture()->mTexData.Status == ImTextureStatus_OK; }));
	CHECK(findTexture() && *reinterpret_cast<const uint32_t*>(findTexture()->mTexData.GetPixelsAt(7, 7)) == kColorA_BGRA);
	ServerShutdown();
}

void Test_ConfigClients()
{
	FolderStartup();
	ContextStartup();
	Config::Client config, configLoaded;
	Internal::StringCopy(config.mClientName, "Config Name");
	Internal::StringCopy(config.mHostName, "config.host");
	config.mHostPort		= 1234;
	config.mConnectAuto		= true;
	config.mBlockTakeover	= true;
	Config::Client::SetConfig(config);
	Config::Client::SaveAll();
	Config::Client::Clear();
	REQUIRE(Config::Client::GetConfigCount() == 0);

	Config::Client::LoadAll();
	CHECK(Config::Client::GetConfigCount() == 1);
	CHECK(Config::Client::GetConfigByIndex(0, configLoaded));
	CHECK(strcmp(configLoaded.mClientName, "Config Name") == 0);
	CHECK(strcmp(configLoaded.mHostName, "config.host") == 0);
	CHECK(configLoaded.mHostPort == 1234);
	CHECK(configLoaded.mConnectAuto);
	CHECK(configLoaded.mBlockTakeover);
}

// A hand edited file can contain anything, never stop the Server over it
void Test_ConfigInvalidType()
{
	FolderStartup();
	ContextStartup();
	const char* const kContents[] = {
		"[1,2]",
		"{\"Version\":\"1\", \"Configs\":5}",
		"{\"Version\":2, \"ServerPort\":\"8000\", \"CompressionEnable\":1, \"FileReceiveFolder\":false, \"Configs\":[3, {\"Name\":7, \"Hostname\":null, \"HostPort\":\"x\", \"Auto\":\"yes\"}]}"
	};
	const uint32_t serverPort		= Config::Server::sPort;
	const bool bCompression			= Config::Server::sCompressionEnable;
	const std::string receiveFolder	= Config::Server::sFileReceiveFolder;
	const Config::Client defaultConfig;
	for(const char* content : kContents)
	{
		std::ofstream("netImgui.cfg") << content;
		Config::Client::LoadAll();
		CHECK(Config::Server::sPort == serverPort);
		CHECK(Config::Server::sCompressionEnable == bCompression);
		CHECK(Config::Server::sFileReceiveFolder == receiveFolder);
	}

	Config::Client config;
	CHECK(Config::Client::GetConfigCount() == 1);
	REQUIRE(Config::Client::GetConfigByIndex(0, config));
	CHECK(strcmp(config.mClientName, defaultConfig.mClientName) == 0);
	CHECK(strcmp(config.mHostName, defaultConfig.mHostName) == 0);
	CHECK(config.mHostPort == defaultConfig.mHostPort);
	CHECK(!config.mConnectAuto);
}

//=================================================================================================
// TESTS : Inputs
//=================================================================================================

// Position of the area displaying the client content
ImVec2 GetClientAreaPos()
{
	const ImGuiWindow* pWindow = ImGui::FindWindowByName(GetServerClient().mWindowID);
	REQUIRE(pWindow);
	return pWindow->DC.CursorStartPos;
}

void SetMouseButton(FakeClient& client, int button, bool bDown)
{
	const uint64_t expectedMask = bDown ? 1ull << button : 0;
	ImGui::GetIO().AddMouseButtonEvent(button, bDown);
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInput.mMouseDownMask == expectedMask; }));
}

// Inputs are only sent to the client with the focus
void InputStartup(FakeClient& client)
{
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	REQUIRE(ServerWaitUntil([&](){ client.Update(); return client.mInputCount > 1; }));
	const ImVec2 areaPos = GetClientAreaPos();
	ImGui::GetIO().AddMousePosEvent(areaPos.x + 100.f, areaPos.y + 100.f);
	SetMouseButton(client, 0, true);
	SetMouseButton(client, 0, false);
	REQUIRE(GetServerClient().mbIsActive);
}

void Test_InputMouse()
{
	FakeClient client;
	InputStartup(client);
	const ImVec2 areaPos = GetClientAreaPos();
	for(int button(0); button<ImGuiMouseButton_COUNT; ++button)
	{
		const int posX = 200 + button, posY = 300 + button*2;
		ImGui::GetIO().AddMousePosEvent(areaPos.x + static_cast<float>(posX), areaPos.y + static_cast<float>(posY));
		CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInput.mMousePos[0] == posX && client.mInput.mMousePos[1] == posY; }));
		SetMouseButton(client, button, true);
		SetMouseButton(client, button, false);
	}

	// Wheel total since connected
	const float wheelV = client.mInput.mMouseWheelVert, wheelH = client.mInput.mMouseWheelHoriz;
	for(int i(1); i<=3; ++i)
	{
		ImGui::GetIO().AddMouseWheelEvent(-1.f, 2.f);
		CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInput.mMouseWheelVert == wheelV + 2.f*static_cast<float>(i); }));
		CHECK(client.mInput.mMouseWheelHoriz == wheelH - static_cast<float>(i));
	}
	ServerShutdown();
}

// Each key has a unique combination of being up/down over the 8 passes, detecting any key mixup
void Test_InputKeys()
{
	FakeClient client;
	InputStartup(client);
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags	|= ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags	|= ImGuiBackendFlags_HasGamepad; // Dear ImGui ignores gamepad keys without this
	io.ConfigInputTrickleEventQueue = false; // Apply every key changes on the same frame
	for(int pass(0); pass<=8; ++pass)
	{
		int firstMismatch	= -1;
		auto isDown			= [pass](int key){ return pass < 8 && ((key+1) & (1 << pass)) != 0; };
		for(int key(0); key<Internal::CmdInput::ImGuiKey_MouseLeft; ++key){
			io.AddKeyEvent(static_cast<ImGuiKey>(ImGuiKey_NamedKey_BEGIN + key), isDown(key));
		}
		const bool bMatch = ServerWaitUntil([&]()
		{
			// These keys also navigate the server windows, which can take the focus away from the client
			ImGui::FocusWindow(ImGui::FindWindowByName(GetServerClient().mWindowID));
			client.Update();
			firstMismatch = -1;
			for(int key(0); firstMismatch == -1 && key<Internal::CmdInput::ImGuiKey_MouseLeft; ++key){
				firstMismatch = client.mInput.IsKeyDown(static_cast<Internal::CmdInput::NetImguiKeys>(key)) != isDown(key) ? key : -1;
			}
			return firstMismatch == -1;
		});
		if( !bMatch ){
			printf("         Problem with key '%s'\n", ImGui::GetKeyName(static_cast<ImGuiKey>(ImGuiKey_NamedKey_BEGIN + firstMismatch)));
		}
		CHECK(bMatch);
	}

	// Modifiers
	const std::pair<ImGuiKey, Internal::CmdInput::NetImguiKeys> mods[] = {
		{ImGuiMod_Ctrl,		Internal::CmdInput::ImGuiKey_ReservedForModCtrl},	{ImGuiMod_Shift,	Internal::CmdInput::ImGuiKey_ReservedForModShift},
		{ImGuiMod_Alt,		Internal::CmdInput::ImGuiKey_ReservedForModAlt},	{ImGuiMod_Super,	Internal::CmdInput::ImGuiKey_ReservedForModSuper}};
	for(const auto& mod : mods)
	{
		io.AddKeyEvent(mod.first, true);
		CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInput.IsKeyDown(mod.second); }));
		io.AddKeyEvent(mod.first, false);
		CHECK(ServerWaitUntil([&](){ client.Update(); return !client.mInput.IsKeyDown(mod.second); }));
	}

	// Gamepad sticks
	for(uint32_t i(0); i<Internal::CmdInput::kAnalog_Count; ++i){
		io.AddKeyAnalogEvent(static_cast<ImGuiKey>(ImGuiKey_GamepadLStickLeft + i), true, 0.1f * static_cast<float>(i+1));
	}
	CHECK(ServerWaitUntil([&]()
	{
		bool bMatch(true);
		client.Update();
		for(uint32_t i(0); i<Internal::CmdInput::kAnalog_Count; ++i){
			bMatch &= client.mInput.mInputAnalog[i] == 0.1f * static_cast<float>(i+1);
		}
		return bMatch;
	}));

	// Gamepad not forwarded while the server doesn't use it
	io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInput.mInputAnalog[0] == 0.f; }));
	CHECK(!client.mInput.IsKeyDown(Internal::CmdInput::ImGuiKey_GamepadLStickLeft));
	ServerShutdown();
}

void Test_InputText()
{
	FakeClient client;
	InputStartup(client);
	std::vector<uint16_t> text = {'H', 'e', 0x00E9, 0x3042, '!'};
	for(uint16_t i(0); i<600; ++i){
		text.push_back(static_cast<uint16_t>(0x0100 + i)); // Too long for 1 input command, like when pasting some text
	}
	for(uint16_t character : text){
		ImGui::GetIO().AddInputCharacter(character);
	}
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputText.size() >= text.size(); }));
	const uint32_t inputCount = client.mInputCount;
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputCount > inputCount+2; }));
	CHECK(client.mInputText == text);
	ServerShutdown();
}

//=================================================================================================
// TESTS : Clipboard
//=================================================================================================
#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
void Test_Clipboard()
{
	FakeClient client, clientOther;
	gClipboard			= "Initial";
	gbClipboardUpdated	= true;
	InputStartup(client);	// Clicks on the client
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Initial"; }));

	const std::string texts[] = {"Text \xC3\xA9", std::string(200000, 'x'), "End"};
	for(const std::string& text : texts)
	{
		REQUIRE(client.SendClipboard((text + " from client").c_str()));
		CHECK(ServerWaitUntil([&](){ client.Update(); return gClipboard == text + " from client"; }));

		gClipboard			= text + " from server";
		gbClipboardUpdated	= true;
		SetMouseButton(client, 0, true);
		SetMouseButton(client, 0, false);
		CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == text + " from server"; }));
	}
	ServerShutdown();
}

// The clipboard can contain passwords, only the client that the user interacts with can access it
void Test_ClipboardPrivacy()
{
	FakeClient client, clientOther;
	gClipboard			= "Secret";
	gbClipboardUpdated	= true;
	FolderStartup();
	ServerStartup();
	auto update = [&](FakeClient& waitOn)
	{
		const uint32_t inputCount = waitOn.mInputCount;	// Inputs are sent after the clipboard
		REQUIRE(ServerWaitUntil([&](){ client.Update(); clientOther.Update(); return waitOn.mInputCount > inputCount + 3; }));
	};
	auto pressKey = [&](FakeClient& waitOn)
	{
		ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftCtrl, true);
		update(waitOn);
		ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftCtrl, false);
		update(waitOn);
	};

	// Connected, displayed and selected, but not used yet
	client.mVersion.mFlags |= static_cast<uint8_t>(Internal::CmdVersion::eFlags::FocusOnConnect);
	ConnectClient(client);
	update(client);
	CHECK(GetServerClient().mbIsVisible);
	CHECK(client.mClipboard.empty());

	// Can't replace the content either, but still gets its own text back
	REQUIRE(client.SendClipboard("Unwanted"));
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Unwanted"; }));
	CHECK(gClipboard == "Secret");

	// Only sent to the client in use
	REQUIRE(clientOther.Connect(Config::Server::sPort));
	REQUIRE(ServerWaitUntil([](){ return ServerClient::Get(1).mbWindowShown; }));
	ServerRunFrames(10); // First client gets its selection back
	const ImVec2 areaPos = GetClientAreaPos();
	ImGui::GetIO().AddMousePosEvent(areaPos.x + 100.f, areaPos.y + 100.f);
	SetMouseButton(client, 0, true);
	SetMouseButton(client, 0, false);
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Secret"; }));
	update(clientOther);
	CHECK(clientOther.mClipboard.empty());
	REQUIRE(clientOther.SendClipboard("Unwanted"));
	CHECK(ServerWaitUntil([&](){ clientOther.Update(); return clientOther.mClipboard == "Unwanted"; }));
	CHECK(gClipboard == "Secret");

	// Something copied later, only sent the next time the client is used. The keyboard works too
	gClipboard			= "Later";
	gbClipboardUpdated	= true;
	update(client);
	CHECK(client.mClipboard == "Secret");
	pressKey(client);
	CHECK(client.mClipboard == "Later");

	// No change accepted once unused for some time
	GetServerClient().mLastUserInputTime -= std::chrono::minutes(1);
	REQUIRE(client.SendClipboard("Unwanted"));
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Unwanted"; }));
	CHECK(gClipboard == "Later");

	// Password manager: previous content is cleared, without sending the new one
	gClipboard			= "Password";
	gbClipboardPrivate	= true;
	gbClipboardUpdated	= true;
	pressKey(client);
	CHECK(client.mClipboard.empty());
	gClipboard			= "Normal";
	gbClipboardPrivate	= false;
	gbClipboardUpdated	= true;
	pressKey(client);
	CHECK(client.mClipboard == "Normal");

	// Disabled by the user, setting is saved
	Config::Server::sClipboardShare = false;
	Config::Client::SaveAll();
	Config::Server::sClipboardShare = true;
	Config::Client::LoadAll();
	CHECK(!Config::Server::sClipboardShare);
	gClipboard			= "Disabled";
	gbClipboardUpdated	= true;
	pressKey(client);
	CHECK(client.mClipboard == "Normal");
	REQUIRE(client.SendClipboard("Own text"));
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Own text"; }));
	CHECK(gClipboard == "Disabled");
	CHECK(clientOther.mClipboard == "Unwanted");
	CHECK(gbClipboardUpdated);	// Not even read

	// Enabled again, receives what was copied in the meantime
	Config::Server::sClipboardShare = true;
	pressKey(client);
	CHECK(client.mClipboard == "Disabled");
	ServerShutdown();
}

#else

// Clipboard is never read or modified when disabled in the build settings, no matter what the user setting is
void Test_ClipboardDisabled()
{
	FakeClient client;
	gClipboard			= "Secret";
	gbClipboardUpdated	= true;
	InputStartup(client);	// Clicks on the client
	REQUIRE(Config::Server::sClipboardShare);
	const uint32_t inputCount = client.mInputCount;
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputCount > inputCount + 3; }));
	CHECK(client.mClipboard.empty());

	// Can still copy/paste inside of itself
	REQUIRE(client.SendClipboard("Own text"));
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Own text"; }));
	CHECK(gClipboard == "Secret");
	CHECK(gbClipboardUpdated);	// Not even read
	ServerShutdown();
}
#endif // NETIMGUI_SERVER_CLIPBOARD_ENABLED

//=================================================================================================
// TESTS : Background
//=================================================================================================
constexpr uint64_t kBackgroundTexID = 1001;
const ImVec4 kBackgroundColor(0.1f, 0.2f, 0.3f, 0.4f);
const ImVec4 kBackgroundTint(1.f, 0.f, 1.f, 1.f);

// True when the client background is made of its own texture, with the requested tint
bool IsBackgroundTextureDrawn()
{
	ServerClient& serverClient	= GetServerClient();
	auto texIt					= serverClient.mTextureTable.find(kBackgroundTexID);
	if( !serverClient.mpBGContext || texIt == serverClient.mTextureTable.end() ){
		return false;
	}
	Internal::ScopedImguiContext scopedCtx(serverClient.mpBGContext);
	for(const ImDrawList* pDrawList : ImGui::GetDrawData()->CmdLists)
	{
		for(const ImDrawCmd& drawCmd : pDrawList->CmdBuffer)
		{
			if( drawCmd.ElemCount > 0 && drawCmd.TexRef._TexData == &texIt->second->mTexData ){
				const ImDrawIdx index = pDrawList->IdxBuffer[static_cast<int>(drawCmd.IdxOffset)];
				return pDrawList->VtxBuffer[static_cast<int>(drawCmd.VtxOffset + index)].col == ImGui::ColorConvertFloat4ToU32(kBackgroundTint);
			}
		}
	}
	return false;
}

void Test_Background()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(!IsBackgroundTextureDrawn());

	// Texture and background using it, both received between 2 server frames
	REQUIRE(client.SendTexture(kBackgroundTexID, Internal::CmdTexture::eType::Create, kColorB, 8));
	REQUIRE(client.SendBackground(kBackgroundColor, kBackgroundTint, kBackgroundTexID));
	REQUIRE(WaitUntil([](){ return !GetServerClient().mPendingBackgroundIn.IsNull(); }));
	CHECK(ServerWaitUntil(IsBackgroundTextureDrawn, 2000));
	CHECK(memcmp(GetServerClient().mBGSettings.mClearColor, &kBackgroundColor, sizeof(kBackgroundColor)) == 0);

	// Texture created again with the same id, without sending the background again
	REQUIRE(client.SendTexture(kBackgroundTexID, Internal::CmdTexture::eType::Create, kColorA, 16));
	REQUIRE(ServerWaitUntil([]()
	{
		auto texIt = GetServerClient().mTextureTable.find(kBackgroundTexID);
		return texIt != GetServerClient().mTextureTable.end() && texIt->second->mTexData.Width == 16;
	}));
	CHECK(ServerWaitUntil(IsBackgroundTextureDrawn, 2000));

	// Back to no texture
	REQUIRE(client.SendBackground(kBackgroundColor, kBackgroundTint, Internal::CmdBackground::kDefaultTexture));
	CHECK(ServerWaitUntil([](){ return !IsBackgroundTextureDrawn(); }));
	ServerShutdown();
}

//=================================================================================================
// TESTS : Server connecting to the client
//=================================================================================================
Config::Client GetClientConfig()
{
	Config::Client config;
	REQUIRE(Config::Client::GetConfigByIndex(0, config));
	return config;
}

bool IsConfigStatus(Config::Client::eStatus status)
{
	return GetClientConfig().mConnectStatus == status;
}

void AddClientConfig(uint32_t port, bool bConnectAuto, bool bBlockTakeover = false)
{
	Config::Client config;
	Internal::StringCopy(config.mClientName, "ConfigName");
	Internal::StringCopy(config.mHostName, "127.0.0.1");
	config.mHostPort		= port;
	config.mConnectAuto		= bConnectAuto;
	config.mBlockTakeover	= bBlockTakeover;
	Config::Client::SetConfig(config);
}

// Automatic connections are only attempted every few seconds, make the next one happen now
void SkipConnectDelay()
{
	Config::Client config	= GetClientConfig();
	config.mConnectLastTime	= Config::Client::TimeStamp();
	Config::Client::SetConfig(config);
}

void Test_ConnectOut()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	REQUIRE(client.Listen());
	AddClientConfig(client.mPort, false, true);
	CHECK(!client.Accept(1000)); // Only connects on request
	for(int i(0); i<2; ++i)
	{
		Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
		CHECK(client.AcceptAndHandshake());
		CHECK(client.mServerVersion.mFlags == static_cast<uint8_t>(Internal::CmdVersion::eFlags::ConnectExclusive)); // From 'BlockTakeover'
		CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected && IsConfigStatus(Config::Client::eStatus::Connected); }));
		CHECK(GetServerClient().mClientConfigID == GetClientConfig().mRuntimeID);
		CHECK(strstr(GetServerClient().mWindowID, "FakeClient (ConfigName #1)") != nullptr);
		REQUIRE(client.SendFrame(kColorA));
		CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
		DisconnectClient(client);
		CHECK(IsConfigStatus(Config::Client::eStatus::Disconnected));
	}
	ServerShutdown();
}

void Test_ConnectOutAuto()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	REQUIRE(client.Listen());
	AddClientConfig(client.mPort, true);
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));

	// Connects again after losing the client. Delay leaves time to see that it was disconnected
	Config::Client::SetProperty_ConnectDelay(GetClientConfig().mRuntimeID);
	DisconnectClient(client);
	SkipConnectDelay();
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));

	// Same after a disconnect by the server user, since the client is still waiting for a connection
	Config::Client::SetProperty_ConnectDelay(GetClientConfig().mRuntimeID);
	GetServerClient().mbDisconnectPending = true;
	CHECK(ServerWaitUntil([&](){ client.Update(); return !client.IsConnected() && GetServerClient().mbIsFree; }));
	SkipConnectDelay();
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
	ServerShutdown();
}

void Test_ConnectOutRefused()
{
	constexpr uint8_t kFlagConnected	= static_cast<uint8_t>(Internal::CmdVersion::eFlags::IsConnected);
	constexpr uint8_t kFlagUnavailable	= static_cast<uint8_t>(Internal::CmdVersion::eFlags::IsUnavailable);
	FakeClient client;
	FolderStartup();
	ServerStartup();
	REQUIRE(client.Listen());
	AddClientConfig(client.mPort, false);
	auto connect = [&client](bool bForce)
	{
		Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, bForce);
		REQUIRE(client.AcceptAndHandshake());
	};

	client.mVersion.mFlags		= kFlagConnected | kFlagUnavailable;
	connect(false);
	CHECK(ServerWaitUntil([](){ return IsConfigStatus(Config::Client::eStatus::ErrorBusy); }));

	client.mVersion.mFlags		= 0;
	client.mVersion.mVersion	= Internal::CmdVersion::eVersion::Initial;
	connect(false);
	CHECK(ServerWaitUntil([](){ return IsConfigStatus(Config::Client::eStatus::ErrorVer); }));

	client.mVersion.mFlags		= kFlagConnected;
	client.mVersion.mVersion	= Internal::CmdVersion::eVersion::_current;
	connect(false);
	CHECK(client.mServerVersion.mFlags == 0);
	CHECK(ServerWaitUntil([](){ return IsConfigStatus(Config::Client::eStatus::Available); }));
	CHECK(!GetServerClient().mbIsConnected);

	// Server user decides to take over the client
	client.mVersion.mFlags		= 0;
	connect(true);
	CHECK(client.mServerVersion.mFlags == static_cast<uint8_t>(Internal::CmdVersion::eFlags::ConnectForce));
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected && IsConfigStatus(Config::Client::eStatus::Connected); }));
	ServerShutdown();
}

// Client waiting on one of the next ports, because the one in its configuration was taken
void Test_ConnectOutNextPort()
{
	FakeClient clientBusy, client;
	FolderStartup();
	ServerStartup();
	REQUIRE(clientBusy.Listen());
	client.mPort = clientBusy.mPort + NETIMGUI_CLIENT_PORT_RETRY;
	REQUIRE(client.Listen());
	AddClientConfig(clientBusy.mPort, false);

	// First client is already taken, but there's another one on the last port. Both must answer at the
	// same time, since the server can reach them in any order and waits on one before the other
	clientBusy.mVersion.mFlags = static_cast<uint8_t>(Internal::CmdVersion::eFlags::IsConnected);
	Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
	std::thread clientThread([&client](){ CHECK(client.AcceptAndHandshake()); });
	CHECK(clientBusy.AcceptAndHandshake());
	clientThread.join();
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected && IsConfigStatus(Config::Client::eStatus::Connected); }));
	CHECK(GetServerClient().mConnectPort == static_cast<int>(client.mPort));

	// Only client found is already taken, report it even if nothing answers on the other ports
	client.StopListening();
	client.CloseConnection();
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
	Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
	CHECK(clientBusy.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return IsConfigStatus(Config::Client::eStatus::Available); }));
	CHECK(GetClientConfig().mConnectPort == clientBusy.mPort);
	ServerShutdown();
}

// Several clients started with the same port, all found with the same configuration
void Test_ConnectOutSamePort()
{
	FakeClient client1, client2;
	FolderStartup();
	ServerStartup();
	REQUIRE(client1.Listen());
	client2.mPort = client1.mPort + 1;
	AddClientConfig(client1.mPort, true);
	CHECK(client1.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(0).mbIsConnected; }));

	// Second client started while already connected to the first one
	REQUIRE(client2.Listen());
	SkipConnectDelay();
	CHECK(client2.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsConnected; }));
	CHECK(ServerClient::Get(0).mbIsConnected);
	CHECK(ServerClient::Get(0).mClientConfigID == ServerClient::Get(1).mClientConfigID);
	CHECK(ServerClient::Get(0).mConnectPort == static_cast<int>(client1.mPort));
	CHECK(ServerClient::Get(1).mConnectPort == static_cast<int>(client2.mPort));
	CHECK(strstr(ServerClient::Get(0).mWindowID, "FakeClient (ConfigName #1)") != nullptr);
	CHECK(strstr(ServerClient::Get(1).mWindowID, "FakeClient (ConfigName #2)") != nullptr);

	// Losing one doesn't affect the other, and it can connect again
	Config::Client::SetProperty_ConnectDelay(GetClientConfig().mRuntimeID);
	client1.CloseConnection();
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(0).mbIsFree.load(); }));
	CHECK(ServerClient::Get(1).mbIsConnected);
	CHECK(IsConfigStatus(Config::Client::eStatus::Connected));
	CHECK(WaitUntil([&](){ SkipConnectDelay(); return client1.AcceptAndHandshake(1000); }, 5000));
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(0).mbIsConnected; }));
	CHECK(strstr(ServerClient::Get(0).mWindowID, "FakeClient (ConfigName #1)") != nullptr);

	// Same when disconnected by the server user
	Config::Client::SetProperty_ConnectDelay(GetClientConfig().mRuntimeID);
	ServerClient::Get(1).mbDisconnectPending = true;
	CHECK(ServerWaitUntil([&](){ client2.Update(); return !client2.IsConnected() && ServerClient::Get(1).mbIsFree; }));
	CHECK(ServerClient::Get(0).mbIsConnected);
	CHECK(WaitUntil([&](){ SkipConnectDelay(); return client2.AcceptAndHandshake(1000); }, 5000));
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsConnected; }));
	CHECK(IsConfigStatus(Config::Client::eStatus::Connected));
	ServerShutdown();
}

// Several configurations with overlapping ports, and clients on assigned ports and the next ones
void Test_ConnectOutAlternate()
{
	FakeClient client1, client2, client1Next, clientBusy;
	FolderStartup();
	ServerStartup();
	REQUIRE(client1.Listen());
	client2.mPort		= client1.mPort + 3; // Also one of the next ports of the first configuration
	client1Next.mPort	= client1.mPort + 1;
	clientBusy.mPort	= client1.mPort + 2;
	AddClientConfig(client1.mPort, true);
	AddClientConfig(client2.mPort, true);
	Config::Client config1, config2;
	REQUIRE(Config::Client::GetConfigByIndex(0, config1) && Config::Client::GetConfigByIndex(1, config2));
	CHECK(client1.AcceptAndHandshake());

	// Never taken by the first configuration, even when it is the only one allowed to connect
	auto delayConfig2 = [&config2](){ Config::Client::SetProperty_ConnectDelay(config2.mRuntimeID); };
	delayConfig2();
	std::this_thread::sleep_for(std::chrono::milliseconds(1200)); // Attempt already started before the delay
	REQUIRE(client2.Listen());
	CHECK(!client2.Accept(3500));
	CHECK(client2.AcceptAndHandshake(8000));
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(0).mbIsConnected && ServerClient::Get(1).mbIsConnected; }));
	CHECK(ServerClient::Get(0).mClientConfigID == config1.mRuntimeID);
	CHECK(ServerClient::Get(1).mClientConfigID == config2.mRuntimeID);

	// Client refusing the connection doesn't slow down the detection of others, and stays reported
	clientBusy.mVersion.mFlags = static_cast<uint8_t>(Internal::CmdVersion::eFlags::IsConnected);
	REQUIRE(clientBusy.Listen());
	CHECK(clientBusy.AcceptAndHandshake());
	client2.StopListening();
	client2.CloseConnection();
	REQUIRE(client1Next.Listen());
	CHECK(client1Next.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsConnected || ServerClient::Get(2).mbIsConnected; }));
	CHECK(!clientBusy.Accept(3000));
	ServerShutdown();
}

// Same port reached with an IPv4 or IPv6 address, in both connection directions
void Test_ConnectIPv6()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	if( !IsIPv6Available() ){
		return;
	}

	// Client reaching the server
	for(const char* host : {"::1", "127.0.0.1"})
	{
		CHECK(client.Connect(Config::Server::sPort, host));
		CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
		CHECK(GetServerClient().mConnectHost[0] != 0);
		CHECK(GetServerClient().mConnectPort != 0);
		REQUIRE(client.SendFrame(kColorA));
		CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
		DisconnectClient(client);
	}

	// Server reaching the client, with an address received from the commandline
	REQUIRE(client.Listen());
	const std::string cmdline = "::1;" + std::to_string(client.mPort);
	CHECK(App::AddTransientClientConfigFromString(cmdline.c_str()));
	CHECK(strcmp(GetClientConfig().mHostName, "::1") == 0);
	CHECK(GetClientConfig().mHostPort == client.mPort);
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
	CHECK(GetServerClient().mConnectPort == static_cast<int>(client.mPort));
	ServerShutdown();
}

//=================================================================================================
// TESTS : Several clients at once
//=================================================================================================
constexpr uint32_t kClientColors[] = {kColorA, kColorB, kColorC};

// Clients use the first free entry
void ConnectClientAt(FakeClient& client, uint32_t clientIndex)
{
	REQUIRE(client.Connect(Config::Server::sPort));
	REQUIRE(WaitUntil([=](){ return ServerClient::Get(clientIndex).mbIsConnected; }));
}

// All clients share the same area, only the selected one is visible
void SelectClient(uint32_t clientIndex)
{
	ServerRunFrames(8); // Server decides on the selection for a few frames after a connection
	REQUIRE(ServerWaitUntil([=]()
	{
		const ServerClient& serverClient = ServerClient::Get(clientIndex);
		if( serverClient.mbIsVisible && serverClient.mbIsActive ){
			return true;
		}
		ImGui::FocusWindow(ImGui::FindWindowByName(serverClient.mWindowID));
		return false;
	}));
}

bool IsOnlyVisibleClient(uint32_t clientIndex)
{
	bool bValid(true);
	for(uint32_t i(0); i<ServerClient::GetCountMax(); ++i){
		bValid &= !ServerClient::Get(i).mbIsConnected || ServerClient::Get(i).mbIsVisible == (i == clientIndex);
	}
	return bValid;
}

// Every clients use the same ID for their texture
void SendClientContent(FakeClient& client, uint32_t color)
{
	REQUIRE(client.SendTexture(1001, Internal::CmdTexture::eType::Create, color, 8));
	REQUIRE(client.SendFrame(color, 1001));
}

bool IsClientContent(uint32_t clientIndex, uint32_t color)
{
	const ServerClient& serverClient	= ServerClient::Get(clientIndex);
	auto texIt							= serverClient.mTextureTable.find(1001);
	return	GetFrameColor(clientIndex) == color && texIt != serverClient.mTextureTable.end() &&
			*reinterpret_cast<const uint32_t*>(texIt->second->mTexData.GetPixelsAt(0, 0)) == color &&
			serverClient.mpImguiDrawData->CmdLists[0]->CmdBuffer[0].TexRef._TexData == &texIt->second->mTexData;
}

void Test_MultipleClients()
{
	FakeClient clients[3], clientNew;
	FolderStartup();
	ServerStartup();
	for(uint32_t i(0); i<3; ++i)
	{
		Internal::StringFormat(clients[i].mVersion.mClientName, "Client%i", static_cast<int>(i));
		ConnectClientAt(clients[i], i);
		SendClientContent(clients[i], kClientColors[i]);
	}
	for(uint32_t i(0); i<3; ++i)
	{
		CHECK(strcmp(ServerClient::Get(i).mInfoName, clients[i].mVersion.mClientName) == 0);
		SelectClient(i);
		CHECK(IsOnlyVisibleClient(i));
		CHECK(ServerWaitUntil([=](){ return IsClientContent(i, kClientColors[i]); }));
	}

	// Losing 1 client doesn't affect the others
	clients[1].CloseConnection();
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsFree.load(); }));
	for(uint32_t i(0); i<3; i+=2)
	{
		const uint32_t color = kClientColors[2-i];
		REQUIRE(clients[i].SendFrame(color));
		SelectClient(i);
		CHECK(ServerWaitUntil([=](){ return GetFrameColor(i) == color; }));
	}

	// New client using the entry of the lost one
	ConnectClientAt(clientNew, 1);
	CHECK(ServerClient::Get(1).mTextureTable.empty());
	SendClientContent(clientNew, 0xFFABCDEF);
	SelectClient(1);
	CHECK(ServerWaitUntil([](){ return IsClientContent(1, 0xFFABCDEF); }));
	CHECK(ServerClient::Get(0).mbIsConnected && ServerClient::Get(2).mbIsConnected);
	ServerShutdown();
}

// Only the selected client receives the inputs
void Test_MultipleClientsInput()
{
	FakeClient clients[2];
	FolderStartup();
	ServerStartup();
	ConnectClientAt(clients[0], 0);
	ConnectClientAt(clients[1], 1);
	ImGuiIO& io		= ImGui::GetIO();
	auto isKeyDown	= [&](int index){ return clients[index].mInput.IsKeyDown(Internal::CmdInput::ImGuiKey_A); };
	auto update		= [&](){ clients[0].Update(); clients[1].Update(); };

	SelectClient(0);
	io.AddKeyEvent(ImGuiKey_A, true);
	io.AddInputCharacter('a');
	io.AddMouseWheelEvent(0.f, 2.f);
	CHECK(ServerWaitUntil([&](){ update(); return isKeyDown(0) && !clients[0].mInputText.empty() && clients[0].mInput.mMouseWheelVert == 2.f; }));

	// Key still down while selecting the other client: released on the first one
	SelectClient(1);
	CHECK(ServerWaitUntil([&](){ update(); return !isKeyDown(0) && isKeyDown(1); }));
	CHECK(clients[1].mInputText.empty() && clients[1].mInput.mMouseWheelVert == 0.f);
	io.AddKeyEvent(ImGuiKey_A, false);
	io.AddInputCharacter('b');
	io.AddMouseWheelEvent(0.f, 3.f);
	CHECK(ServerWaitUntil([&](){ update(); return !isKeyDown(1) && !clients[1].mInputText.empty() && clients[1].mInput.mMouseWheelVert == 3.f; }));

	const uint32_t inputCount = clients[0].mInputCount;
	CHECK(ServerWaitUntil([&](){ update(); return clients[0].mInputCount > inputCount+2; }));
	CHECK(clients[0].mInputText == std::vector<uint16_t>(1, 'a') && clients[0].mInput.mMouseWheelVert == 2.f);
	CHECK(clients[1].mInputText == std::vector<uint16_t>(1, 'b'));

	// Client not visible is asked to stop drawing
	CHECK(clients[0].mInput.mDesiredFps == 0.f && clients[1].mInput.mDesiredFps > 0.f);
	ServerShutdown();
}

void Test_ServerFull()
{
	FolderStartup();
	ServerStartup();
	const uint32_t countMax = ServerClient::GetCountMax();
	std::vector<FakeClient> clients(countMax);
	for(uint32_t i(0); i<countMax; ++i){
		ConnectClientAt(clients[i], i);
	}
	ServerRunFrames(5);

	// One too many: refused without affecting the others
	FakeClient clientExtra;
	REQUIRE(clientExtra.ConnectSilent(Config::Server::sPort));
	CHECK(!clientExtra.Handshake());
	ServerRunFrames(5);
	for(uint32_t i(0); i<countMax; ++i){
		CHECK(ServerClient::Get(i).mbIsConnected && !ServerClient::Get(i).mbIsReleased);
	}

	// Accepted once there's room
	const uint32_t indexFreed = countMax/2;
	clients[indexFreed].CloseConnection();
	REQUIRE(ServerWaitUntil([=](){ return ServerClient::Get(indexFreed).mbIsFree.load(); }));
	CHECK(clientExtra.Connect(Config::Server::sPort));
	CHECK(ServerWaitUntil([=](){ return ServerClient::Get(indexFreed).mbIsConnected; }));
	ServerShutdown();
}

//=================================================================================================
// TESTS : Windows and menus
//=================================================================================================

// Part of a Dear ImGui item ID, either a name or a number given to 'PushID'
struct ItemID
{
	ItemID(const char* name) : mName(name){}
	ItemID(int number) : mNumber(number){}
	const char*	mName	= nullptr;
	int			mNumber	= 0;
};

bool IsWindowShown(const char* name)
{
	const ImGuiWindow* pWindow = ImGui::FindWindowByName(name);
	return pWindow && pWindow->Active;
}

// Same result as a user clicking on the item, or moving to it with the keyboard and pressing 'Space'
void ClickItem(const char* windowName, std::initializer_list<ItemID> path)
{
	REQUIRE(IsWindowShown(windowName));
	ImGuiID id = ImGui::FindWindowByName(windowName)->ID;
	for(const ItemID& item : path){
		id = item.mName ? ImHashStr(item.mName, 0, id) : ImHashData(&item.mNumber, sizeof(item.mNumber), id);
	}
	ImGui::ActivateItemByID(id);
	ServerRunFrames(4);
}

void ClickMainMenu(const char* name)
{
	ClickItem("##MainMenuBar", {"##MenuBar", name, ""});
}

// Click on something inside the 'Clients' menu, opening it first when needed
void ClickClientsMenu(std::initializer_list<ItemID> path)
{
	if( !IsWindowShown("###Menu_00") ){
		ClickMainMenu("Clients");
	}
	ClickItem("###Menu_00", path);
}

// Replace the content of a text field
void EditText(const char* windowName, std::initializer_list<ItemID> path, const char* text)
{
	ClickItem(windowName, path);
	REQUIRE(ImGui::GetIO().WantTextInput);
	ImGui::GetIO().AddInputCharactersUTF8(text);
	ServerRunFrames(4);
}

void MouseClick(const ImVec2& pos)
{
	ImGui::GetIO().AddMousePosEvent(pos.x, pos.y);
	ServerRunFrames(3);
	ImGui::GetIO().AddMouseButtonEvent(0, true);
	ServerRunFrames(3);
	ImGui::GetIO().AddMouseButtonEvent(0, false);
	ServerRunFrames(3);
}

// Select a client by clicking on its tab, like a user
void ClickTab(uint32_t clientIndex)
{
	const ImGuiWindow* pWindow = ImGui::FindWindowByName(ServerClient::Get(clientIndex).mWindowID);
	REQUIRE(pWindow && pWindow->DockNode && pWindow->DockNode->TabBar);
	ImGuiTabBar* pTabBar	= pWindow->DockNode->TabBar;
	const ImGuiTabItem* pTab= ImGui::TabBarFindTabByID(pTabBar, pWindow->TabId);
	REQUIRE(pTab);
	MouseClick(ImVec2(pTabBar->BarRect.Min.x + pTab->Offset + 10.f, pTabBar->BarRect.GetCenter().y));
	REQUIRE(IsOnlyVisibleClient(clientIndex));
}

#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
// Text copied in a client is available in the next one selected
void Test_ClipboardTabs()
{
	FakeClient clients[3];
	gClipboard			= "Initial";
	gbClipboardUpdated	= true;
	FolderStartup();
	ServerStartup();
	for(uint32_t i(0); i<3; ++i){
		ConnectClientAt(clients[i], i);
	}
	ServerRunFrames(12);
	auto update			= [&](){ for(FakeClient& client : clients){ client.Update(); } };
	auto waitClipboard	= [&](uint32_t index, const std::string& text){ return ServerWaitUntil([&](){ update(); return clients[index].mClipboard == text; }); };
	auto pressCopy		= [&]()
	{
		for(bool bDown : {true, false}){
			ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftCtrl, bDown);
			ImGui::GetIO().AddKeyEvent(ImGuiKey_C, bDown);
			ServerRunFrames(4);
		}
	};
	CHECK(clients[0].mClipboard.empty() && clients[1].mClipboard.empty() && clients[2].mClipboard.empty());

	// Selecting a tab is enough, without clicking or typing in the client
	for(uint32_t i : {1u, 0u}){
		ClickTab(i);
		CHECK(waitClipboard(i, "Initial"));
	}

	for(uint32_t i(0); i<4; ++i)
	{
		const uint32_t from		= i % 2;
		const uint32_t to		= 1 - from;
		const std::string text	= "Text " + std::to_string(i);
		pressCopy();
		REQUIRE(clients[from].SendClipboard(text.c_str()));
		CHECK(ServerWaitUntil([&](){ return gClipboard == text; }));
		ClickTab(to);
		CHECK(waitClipboard(to, text));
		CHECK(waitClipboard(from, text)); // Can also paste it in itself
	}
	CHECK(clients[2].mClipboard.empty()); // Never used

	// Not accepted from a client that isn't visible anymore, which gets the shared content back once selected
	pressCopy();
	ClickTab(1);
	REQUIRE(clients[0].SendClipboard("Hidden"));
	CHECK(waitClipboard(0, "Hidden"));
	ServerRunFrames(4);
	CHECK(gClipboard == "Text 3" && clients[1].mClipboard == "Text 3");
	ClickTab(0);
	CHECK(waitClipboard(0, "Text 3"));

	// Something was copied in another program after the last use of the client
	pressCopy();
	gClipboard			= "Other program";
	gbClipboardUpdated	= true;
	ServerRunFrames(2);
	REQUIRE(clients[0].SendClipboard("Too late"));
	CHECK(waitClipboard(0, "Too late"));
	CHECK(gClipboard == "Other program");

	// Client selecting itself while the user is busy
	clients[2].CloseConnection();
	REQUIRE(ServerWaitUntil([](){ return ServerClient::Get(2).mbIsFree.load(); }));
	clients[2].mVersion.mFlags |= static_cast<uint8_t>(Internal::CmdVersion::eFlags::FocusOnConnect);
	ConnectClientAt(clients[2], 2);
	for(int i(0); i<30; ++i)
	{
		const ImVec2 areaPos = GetClientAreaPos();
		ImGui::GetIO().AddMousePosEvent(areaPos.x, areaPos.y - 200.f);	// Outside of clients
		ImGui::GetIO().AddMouseButtonEvent(1, i % 2 == 0);
		ServerRunFrames(1);
		update();
	}
	CHECK(IsOnlyVisibleClient(2));
	CHECK(clients[2].mClipboard.empty());
	ServerShutdown();
}

// The clipboard is always received before the input asking to paste it
void Test_ClipboardPasteOrder()
{
	FakeClient client;
	InputStartup(client);
	for(int i(0); i<200; ++i)
	{
		const std::string text	= "Text " + std::to_string(i);
		gClipboard				= text;
		gbClipboardUpdated		= true;
		client.mbClipboardAtPaste = false;
		client.mClipboardAtPaste.clear();
		ImGui::GetIO().ConfigInputTrickleEventQueue = false; // Both keys and clipboard on the same frame
		ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftCtrl, true);
		ImGui::GetIO().AddKeyEvent(ImGuiKey_V, true);
		REQUIRE(ServerWaitUntil([&](){ client.Update(); return client.mbClipboardAtPaste; }));
		CHECK(client.mClipboardAtPaste == text);
		ImGui::GetIO().AddKeyEvent(ImGuiKey_V, false);
		ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftCtrl, false);
		REQUIRE(ServerWaitUntil([&](){ client.Update(); return !client.mInput.IsKeyDown(Internal::CmdInput::ImGuiKey_V); }));
	}
	ServerShutdown();
}

#endif // NETIMGUI_SERVER_CLIPBOARD_ENABLED

// Small cross on the right side of the client tab
void ClickTabClose(uint32_t clientIndex)
{
	const ImGuiWindow* pWindow = ImGui::FindWindowByName(ServerClient::Get(clientIndex).mWindowID);
	REQUIRE(pWindow && pWindow->DockNode && pWindow->DockNode->TabBar);
	ImGuiTabBar* pTabBar	= pWindow->DockNode->TabBar;
	const ImGuiTabItem* pTab= ImGui::TabBarFindTabByID(pTabBar, pWindow->TabId);
	REQUIRE(pTab);
	const float tabRight	= pTabBar->BarRect.Min.x + pTab->Offset + pTab->Width;
	MouseClick(ImVec2(tabRight - ImGui::GetStyle().FramePadding.x - ImGui::GetFontSize()/2.f, pTabBar->BarRect.GetCenter().y));
}

// Window selected when a new client connects
void Test_ConnectSelection()
{
	FakeClient clients[4];
	FolderStartup();
	ServerStartup();
	ServerRunFrames(3);
	CHECK(IsWindowShown("Log"));
	ConnectClientAt(clients[0], 0);
	ServerRunFrames(10);
	CHECK(IsOnlyVisibleClient(0));

	// Selection doesn't change by default
	ConnectClientAt(clients[1], 1);
	ServerRunFrames(10);
	CHECK(IsOnlyVisibleClient(0));

	// Client asking for it
	clients[2].mVersion.mFlags = static_cast<uint8_t>(Internal::CmdVersion::eFlags::FocusOnConnect);
	ConnectClientAt(clients[2], 2);
	ServerRunFrames(10);
	CHECK(IsOnlyVisibleClient(2));

	ConnectClientAt(clients[3], 3);
	ServerRunFrames(10);
	CHECK(IsOnlyVisibleClient(2));

	// Selected by the server user, from the list of clients
	ClickClientsMenu({"##TableClients", "##Instances", 1, 1, "FakeClient"});
	ServerRunFrames(5);
	CHECK(IsOnlyVisibleClient(1));
	ServerShutdown();
}

// Content of the log window, using its copy button
const std::string& GetLog()
{
	ServerRunFrames(3);
	ClickItem("Log", {"Copy to clipboard"});
	return gClipboard;
}

// How many log entries contain this text
int GetLogCount(const char* text)
{
	int count(0);
	const std::string& log = GetLog();
	for(size_t pos(log.find(text)); pos != std::string::npos; pos = log.find(text, pos+1)){
		++count;
	}
	return count;
}

#if NETIMGUI_SERVER_APPROVAL_ENABLED
void SetRemoteAddress(const char* address)
{
	std::lock_guard<std::mutex> guard(gRemoteAddressLock);
	gRemoteAddress = address;
}

bool IsApprovalShown()
{
	return IsWindowShown("New client##Approval");
}

// Click on a button of the popup with the mouse, once it accepts it
void AnswerApproval(bool bAllow)
{
	REQUIRE(ServerWaitUntil([](){ return IsApprovalShown(); }));
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	ServerRunFrames(4);
	const ImGuiWindow* pWindow	= ImGui::FindWindowByName("New client##Approval");
	const float posX			= pWindow->Pos.x + pWindow->Size.x * (bAllow ? 0.75f : 0.25f);
	MouseClick(ImVec2(posX, pWindow->Pos.y + pWindow->Size.y - ImGui::GetStyle().WindowPadding.y - 5.f));
	REQUIRE(ServerWaitUntil([](){ return !IsApprovalShown(); }));
}

void Test_Approval()
{
	FakeClient client, clientOther;
	FolderStartup();
	ServerStartup();
	gClipboard			= "Secret";
	gbClipboardUpdated	= true;

	// Nothing is exchanged with an unknown client, not even the user name
	SetRemoteAddress("10.0.0.1");
	Internal::StringCopy(client.mVersion.mClientName, "Name\nFake line");
	REQUIRE(client.Connect(Config::Server::sPort));
	CHECK(strcmp(client.mServerVersion.mClientName, "NetImgui Server") == 0);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return IsApprovalShown(); }));
	NetImguiServer::Network::ApprovalRequest request;
	REQUIRE(NetImguiServer::Network::GetApprovalRequest(request));
	CHECK(request.mAddress == "10.0.0.1" && request.mClientName == "Name Fake line");

	// Keyboard and early clicks are ignored
	for(ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Space, ImGuiKey_Escape}){
		ImGui::GetIO().AddKeyEvent(key, true);
		ServerRunFrames(3);
		ImGui::GetIO().AddKeyEvent(key, false);
		ServerRunFrames(3);
	}
	CHECK(IsApprovalShown());
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	for(ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Space, ImGuiKey_Escape}){
		ImGui::GetIO().AddKeyEvent(key, true);
		ServerRunFrames(3);
		ImGui::GetIO().AddKeyEvent(key, false);
		ServerRunFrames(3);
	}
	CHECK(IsApprovalShown());
	client.Update();
	CHECK(client.IsConnected() && client.mInputCount == 0 && client.mClipboard.empty());
	CHECK(!GetServerClient().mbIsConnected && !GetServerClient().mbIsFree);
	CHECK(GetFrameColor() == 0);

	// Accepted, what was already sent is then used
	AnswerApproval(true);
	CHECK(ServerWaitUntil([&](){ client.Update(); return GetFrameColor() == kColorA && client.mInputCount > 1; }));
	DisconnectClient(client);

	// Remembered for this address, that can now know the name of the user
	REQUIRE(client.Connect(Config::Server::sPort));
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
	CHECK(strcmp(client.mServerVersion.mClientName, App::HAL_GetServerName()) == 0);

	// But not for others
	SetRemoteAddress("10.0.0.2");
	REQUIRE(clientOther.Connect(Config::Server::sPort));
	AnswerApproval(false);
	CHECK(ServerWaitUntil([&](){ clientOther.Update(); return !clientOther.IsConnected() && ServerClient::Get(1).mbIsFree; }));
	CHECK(GetServerClient().mbIsConnected);

	// Refused without asking again, before even answering it
	REQUIRE(clientOther.ConnectSilent(Config::Server::sPort));
	CHECK(!clientOther.Receive(clientOther.mServerVersion, 1000));
	ServerRunFrames(10);
	CHECK(!IsApprovalShown());
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsFree.load(); }));

	DisconnectClient(client);
	ServerRunFrames(10);
	CHECK(GetLogCount("is waiting for the approval of the server user") == 2);
	CHECK(GetLogCount("\nFake line") == 0);
	CHECK(GetLogCount("Clients of address '10.0.0.1' allowed by the server user") == 1);
	CHECK(GetLogCount("Clients of address '10.0.0.2' refused by the server user") == 1);
	CHECK(GetLogCount("Allowed by the server user, using Dear ImGui") == 1);
	CHECK(GetLogCount("Refused a client of address '10.0.0.2'") == 1);
	ServerShutdown();
}

void Test_ApprovalWaiting()
{
	FakeClient clients[5], clientLocal;
	FolderStartup();
	ServerStartup();

	// Only 1 popup for the same address, and no more than 4 clients waiting
	SetRemoteAddress("10.0.0.1");
	for(int i(0); i<4; ++i){
		REQUIRE(clients[i].Connect(Config::Server::sPort));
	}
	REQUIRE(clients[4].Connect(Config::Server::sPort));
	CHECK(ServerWaitUntil([&](){ clients[4].Update(); return !clients[4].IsConnected(); }));

	// Others can still connect
	SetRemoteAddress("");
	REQUIRE(clientLocal.Connect(Config::Server::sPort));
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(4).mbIsConnected; }));

	AnswerApproval(true);
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(0).mbIsConnected && ServerClient::Get(1).mbIsConnected && ServerClient::Get(2).mbIsConnected && ServerClient::Get(3).mbIsConnected; }));

	// Waits for the other popup to be closed, and doesn't prevent the server from closing
	ClickMainMenu("Settings");
	REQUIRE(ServerWaitUntil([](){ return IsWindowShown("Server Configuration"); }));
	SetRemoteAddress("10.0.0.2");
	REQUIRE(clients[4].Connect(Config::Server::sPort));
	ServerRunFrames(10);
	CHECK(IsWindowShown("Server Configuration") && !IsApprovalShown());
	ClickItem("Server Configuration", {"Cancel"});
	CHECK(ServerWaitUntil([](){ return IsApprovalShown(); }));
	ServerShutdown();
}

void Test_ApprovalConfig()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	SetRemoteAddress("10.0.0.1");
	REQUIRE(client.Listen());
	AddClientConfig(client.mPort, true);
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
	CHECK(!IsApprovalShown());
	CHECK(strcmp(client.mServerVersion.mClientName, App::HAL_GetServerName()) == 0);
	ServerShutdown();
}
#endif // NETIMGUI_SERVER_APPROVAL_ENABLED

void Test_LogWindow()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	Internal::StringCopy(client.mVersion.mImguiVerName, "1.2.3");
	Internal::StringCopy(client.mVersion.mNetImguiVerName, "4.5.6");
	ConnectClientAt(client, 0);
	DisconnectClient(client);
	ServerRunFrames(10);
	ClickItem("Log", {"Copy to clipboard"});
	CHECK(gClipboard.find("\tInfo\tWaiting for clients on port") != std::string::npos);
	CHECK(gClipboard.find("\tInfo\tConnected to client") < gClipboard.find("\tInfo\tDisconnected from client"));
	CHECK(gClipboard.find("(FakeClient): Requested by the client, using Dear ImGui 1.2.3 and NetImgui 4.5.6\n") != std::string::npos);
	CHECK(gClipboard.find("(FakeClient): Connection closed by the client, or lost\n") != std::string::npos);

	// Disconnect asked by the server user
	ConnectClientAt(client, 0);
	GetServerClient().mbDisconnectPending = true;
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
	ServerRunFrames(10);
	CHECK(GetLogCount("(FakeClient): Requested by the server user\n") == 1);

	// Failed connection asked by the user
	AddClientConfig(GetFreePort(), false);
	Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
	CHECK(ServerWaitUntil([](){
		ClickItem("Log", {"Copy to clipboard"});
		return gClipboard.find("\tError\tNo client waiting for a connection") != std::string::npos;
	}));

	// Request from the commandline, or forwarded by another process
	CHECK(App::AddTransientClientConfigFromString("127.0.0.1;1234"));
	ClickItem("Log", {"Copy to clipboard"});
	CHECK(gClipboard.find("\tInfo\tExternal request to connect to client '127.0.0.1:1234'") != std::string::npos);

	// Identical messages are merged, and the oldest ones are dropped
	for(int i(0); i<2000; ++i){
		NetImguiServer::UI::Log(NetImguiServer::UI::eLogType::Error, "Entry %i", i/2);
	}
	NetImguiServer::UI::Log(NetImguiServer::UI::eLogType::Error, "Last");
	ServerRunFrames(3);
	ClickItem("Log", {"Copy to clipboard"});
	CHECK(std::count(gClipboard.begin(), gClipboard.end(), '\n') == 1000);
	CHECK(gClipboard.find("\tError\tEntry 0\n") == std::string::npos);
	CHECK(gClipboard.find("\tError\tEntry 1\n") != std::string::npos);
	CHECK(gClipboard.find("\tError\tLast\n") != std::string::npos);
	ServerShutdown();
}

// Auto connect only reports a failure when it is new, no matter how many times it happens
void Test_LogAutoConnect()
{
	constexpr char kFailure[] = "\tError\tCould not connect to client";
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ServerRunFrames(10);
	auto failConnection = [&client]()
	{
		REQUIRE(client.Accept(10000));
		client.CloseConnection();
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		NetImguiServer::UI::Log(NetImguiServer::UI::eLogType::Info, "Separator"); // Never merged with the next entry
	};
	REQUIRE(client.Listen());
	AddClientConfig(client.mPort, true);
	failConnection();
	CHECK(GetLogCount(kFailure) == 1);
	failConnection();
	CHECK(GetLogCount(kFailure) == 1);

	// New once it was able to connect
	REQUIRE(client.AcceptAndHandshake(10000));
	REQUIRE(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
	DisconnectClient(client);
	ServerRunFrames(10);
	CHECK(GetLogCount("(FakeClient): Auto connect with config 'ConfigName', using Dear ImGui") == 1);
	failConnection();
	CHECK(ServerWaitUntil([&](){ return GetLogCount(kFailure) == 2; }));
	ServerShutdown();
}

// Configuration that can't be used, because it would connect to this server
void Test_LogServerPort()
{
	constexpr char kFailure[] = "\tError\tConfig 'ConfigName' can't be used to connect";
	FolderStartup();
	ServerStartup();
	ServerRunFrames(10);
	AddClientConfig(Config::Server::sPort, true);
	CHECK(ServerWaitUntil([&](){ return GetLogCount(kFailure) == 1; }));

	// Only reported once for auto connect, and every time for the user
	NetImguiServer::UI::Log(NetImguiServer::UI::eLogType::Info, "Separator");
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	CHECK(GetLogCount(kFailure) == 1);
	Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
	CHECK(ServerWaitUntil([&](){ return GetLogCount(kFailure) == 2; }));
	CHECK(!GetClientConfig().IsConnecting());
	ServerShutdown();
}

// Settings that can't be read or saved
void Test_LogSettings()
{
	FolderStartup();
	ServerStartup();
	ServerRunFrames(10);
	std::ofstream("netImgui.cfg") << "{ invalid";
	Config::Client::LoadAll();
	CHECK(GetLogCount("\tError\tIgnored settings file 'netImgui.cfg'") == 1);

	// Saved in at least 1 file, nothing to report
	Config::Client::SaveAll();
	REQUIRE(SetFileAttributesA("netImgui.cfg", FILE_ATTRIBUTE_READONLY));
	Config::Client::SaveAll();
	REQUIRE(SetFileAttributesA("netImgui_2.cfg", FILE_ATTRIBUTE_READONLY));
	Config::Client::SaveAll();
	CHECK(GetLogCount("\tError\tCould not") == 0);

	REQUIRE(SetFileAttributesA("Shared\\netImgui.cfg", FILE_ATTRIBUTE_READONLY));
	Config::Client::SaveAll();
	CHECK(GetLogCount("\tError\tCould not save the settings") == 1);
	ServerShutdown();
}

// Closing a client window asks for a confirmation first
void Test_WindowClose()
{
	FakeClient clients[2];
	FolderStartup();
	ServerStartup();
	ConnectClientAt(clients[0], 0);
	ConnectClientAt(clients[1], 1);
	SelectClient(0); // Last tab viewed is selected back, after closing the other client
	SelectClient(1);
	CHECK(!IsWindowShown("Confirmation##DEL"));
	ClickTabClose(1);
	CHECK(IsWindowShown("Confirmation##DEL"));
	ClickItem("Confirmation##DEL", {"Cancel"});
	CHECK(!IsWindowShown("Confirmation##DEL"));
	CHECK(!ServerClient::Get(1).mbDisconnectPending && ServerClient::Get(1).mbIsConnected);

	ClickTabClose(1);
	ClickItem("Confirmation##DEL", {"Yes"});
	CHECK(!IsWindowShown("Confirmation##DEL"));
	CHECK(ServerWaitUntil([&](){ clients[1].Update(); return !clients[1].IsConnected() && ServerClient::Get(1).mbIsFree; }));
	ServerRunFrames(10);
	CHECK(IsOnlyVisibleClient(0));
	ServerShutdown();
}

void Test_WindowPlacement()
{
	FolderStartup();
	App::UpdateWindowPlacement(-50, 20, 1111, 777, true);
	for(int& value : Config::Server::sWindowPlacement){
		value = 0;
	}
	Config::Server::sWindowMaximized = false;

	// Settings file loaded by the first call
	App::WindowPlacement placement = App::GetWindowPlacement();
	CHECK(placement.x == -50 && placement.y == 20);
	CHECK(placement.w == 1111 && placement.h == 777);
	CHECK(placement.isMaximized);

	// Window always big enough to be usable
	App::UpdateWindowPlacement(0, 0, 10, 0, false);
	placement = App::GetWindowPlacement();
	CHECK(placement.w == 100 && placement.h == 100);
	CHECK(!placement.isMaximized);
}

void Test_MenuSettings()
{
	constexpr char kWindow[] = "Server Configuration";
	FolderStartup();
	ServerStartup();
	ServerRunFrames(3);
	REQUIRE(Config::Server::sCompressionEnable);
	ClickMainMenu("Settings");
	CHECK(IsWindowShown(kWindow));
	ClickItem(kWindow, {"Use Compression"});
	ClickItem(kWindow, {"Cancel"});
	CHECK(!IsWindowShown(kWindow));
	CHECK(Config::Server::sCompressionEnable);
	CHECK(FileRead("netImgui.cfg").empty());

	const uint32_t port = Config::Server::sPort;
	ClickMainMenu("Settings");
	ClickItem(kWindow, {"Use Compression"});
	ClickItem(kWindow, {"Save"});
	CHECK(!IsWindowShown(kWindow));
	CHECK(!Config::Server::sCompressionEnable);
	CHECK(Config::Server::sPort == port);
	CHECK(FileRead("netImgui.cfg").find("\"FileReceiveFolder\": \"Received\"") != std::string::npos);

	// Clients are told about the change
	FakeClient client;
	ConnectClient(client);
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputCount > 1; }));
	CHECK(!client.mInput.mCompressionUse);

	ClickMainMenu("About");
	CHECK(IsWindowShown("About NetImgui..."));
	ClickItem("About NetImgui...", {"Close"});
	CHECK(!IsWindowShown("About NetImgui..."));
	ServerShutdown();
}

// Everything that can be done with a client configuration, from the 'Clients' menu
void Test_MenuClients()
{
	constexpr char kWindowEdit[]	= "Edit Client Info";
	constexpr char kWindowConfirm[]	= "Confirmation##DEL";
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ServerRunFrames(3);
	REQUIRE(client.Listen());

	// Add
	ClickClientsMenu({"Add Client Config"});
	CHECK(IsWindowShown(kWindowEdit));
	EditText(kWindowEdit, {"Display Name"}, "NewConfig");
	EditText(kWindowEdit, {"Host Name"}, "127.0.0.1");
	EditText(kWindowEdit, {"Host Port", ""}, std::to_string(client.mPort).c_str());
	CHECK(Config::Client::GetConfigCount() == 0);
	ClickItem(kWindowEdit, {"Save"});
	CHECK(!IsWindowShown(kWindowEdit));
	CHECK(Config::Client::GetConfigCount() == 1);
	CHECK(strcmp(GetClientConfig().mClientName, "NewConfig") == 0);
	CHECK(strcmp(GetClientConfig().mHostName, "127.0.0.1") == 0);
	CHECK(GetClientConfig().mHostPort == client.mPort);
	CHECK(FileRead("netImgui.cfg").find("NewConfig") != std::string::npos);

	// Edit, then change our mind
	ClickClientsMenu({"##TableClients", 0, " ... "});
	EditText(kWindowEdit, {"Display Name"}, "Canceled");
	ClickItem(kWindowEdit, {"Cancel"});
	CHECK(!IsWindowShown(kWindowEdit));
	CHECK(strcmp(GetClientConfig().mClientName, "NewConfig") == 0);

	// Connect
	ClickClientsMenu({"##TableClients", 0, "Connect"});
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected && IsConfigStatus(Config::Client::eStatus::Connected); }));
	ServerRunFrames(10); // New window takes the focus, closing the menu

	// Connect to another client started with the same port
	FakeClient client2;
	client2.mPort = client.mPort + 1;
	REQUIRE(client2.Listen());
	ClickClientsMenu({"##TableClients", 0, "Connect"});
	CHECK(client2.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsConnected; }));
	client2.StopListening();
	client2.CloseConnection();
	CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsFree.load(); }));
	CHECK(IsConfigStatus(Config::Client::eStatus::Connected));

	// Disconnect
	ClickClientsMenu({"##TableClients", "##Instances", 1, 0, "Disconnect"});
	CHECK(IsWindowShown(kWindowConfirm));
	ClickItem(kWindowConfirm, {"Yes"});
	CHECK(ServerWaitUntil([&](){ client.Update(); return !client.IsConnected() && GetServerClient().mbIsFree; }));
	client.StopListening();

	// Automatic connection
	REQUIRE(!GetClientConfig().mConnectAuto);
	ClickClientsMenu({"##TableClients", 0, "##auto"});
	CHECK(GetClientConfig().mConnectAuto);
	ClickClientsMenu({"##TableClients", 0, "##auto"});
	CHECK(!GetClientConfig().mConnectAuto);

	// Delete
	ClickClientsMenu({"##TableClients", 0, " - "});
	CHECK(IsWindowShown(kWindowConfirm));
	ClickItem(kWindowConfirm, {"Cancel"});
	CHECK(Config::Client::GetConfigCount() == 1);
	ClickClientsMenu({"##TableClients", 0, " - "});
	ClickItem(kWindowConfirm, {"Yes"});
	CHECK(Config::Client::GetConfigCount() == 0);
	CHECK(FileRead("netImgui.cfg").find("NewConfig") == std::string::npos);
	ServerShutdown();
}

// Configuration stays available while it is connected to a client
void Test_MenuClientsConnected()
{
	FakeClient client1, client2;
	FolderStartup();
	ServerStartup();
	REQUIRE(client1.Listen());
	client2.mPort = client1.mPort + 1;
	REQUIRE(client2.Listen());
	AddClientConfig(client1.mPort, true);

	// Both must answer at the same time, since the server can reach them in any order
	std::thread clientThread([&client2](){ CHECK(client2.AcceptAndHandshake()); });
	CHECK(client1.AcceptAndHandshake());
	clientThread.join();
	REQUIRE(ServerWaitUntil([](){ return ServerClient::Get(0).mbIsConnected && ServerClient::Get(1).mbIsConnected; }));
	ServerRunFrames(10); // New windows take the focus, closing the menu
	const int index1			= ServerClient::Get(0).mConnectPort == static_cast<int>(client1.mPort) ? 0 : 1;
	ServerClient& serverClient1	= ServerClient::Get(static_cast<uint32_t>(index1));
	ServerClient& serverClient2	= ServerClient::Get(static_cast<uint32_t>(1-index1));

	// Disconnected by the user: can ask for this client again, without waiting on the automatic connection
	ClickClientsMenu({"##TableClients", "##Instances", 1, index1, "Disconnect"});
	ClickItem("Confirmation##DEL", {"Yes"});
	CHECK(ServerWaitUntil([&](){ client1.Update(); return !client1.IsConnected() && serverClient1.mbIsFree; }));
	CHECK(serverClient2.mbIsConnected);
	ClickClientsMenu({"##TableClients", 0, "Connect"});
	CHECK(client1.AcceptAndHandshake());
	CHECK(ServerWaitUntil([&](){ return serverClient1.mbIsConnected; }));
	ServerRunFrames(10);

	// Configuration modified without affecting the connections, or losing its connection status
	Config::Client configOld = GetClientConfig();
	configOld.mConnectStatus = Config::Client::eStatus::Connecting;
	Config::Client::SetConfig(configOld);
	CHECK(IsConfigStatus(Config::Client::eStatus::Connected));
	ClickClientsMenu({"##TableClients", 0, "##auto"});
	CHECK(!GetClientConfig().mConnectAuto);
	ClickClientsMenu({"##TableClients", 0, " ... "});
	EditText("Edit Client Info", {"Display Name"}, "Edited");
	ClickItem("Edit Client Info", {"Save"});
	CHECK(strcmp(GetClientConfig().mClientName, "Edited") == 0);
	CHECK(serverClient1.mbIsConnected && serverClient2.mbIsConnected);

	// Connected clients stay in the list after deleting their configuration
	ClickClientsMenu({"##TableClients", 0, " - "});
	ClickItem("Confirmation##DEL", {"Yes"});
	CHECK(Config::Client::GetConfigCount() == 0);
	CHECK(serverClient1.mbIsConnected && serverClient2.mbIsConnected);
	ClickClientsMenu({"##TableClients", "##Instances", 1, index1, "Disconnect"});
	ClickItem("Confirmation##DEL", {"Yes"});
	CHECK(ServerWaitUntil([&](){ client1.Update(); return !client1.IsConnected() && serverClient1.mbIsFree; }));
	CHECK(serverClient2.mbIsConnected);
	ServerShutdown();
}

//=================================================================================================
// TESTS : Address of clients
//=================================================================================================
void Test_LocalNetwork()
{
	auto getAddress = [](const char* text)
	{
		sockaddr_storage address = {};
		if( strchr(text, ':') ){
			address.ss_family = AF_INET6;
			REQUIRE(inet_pton(AF_INET6, text, &reinterpret_cast<sockaddr_in6&>(address).sin6_addr) == 1);
		}
		else{
			address.ss_family = AF_INET;
			REQUIRE(inet_pton(AF_INET, text, &reinterpret_cast<sockaddr_in&>(address).sin_addr) == 1);
		}
		return address;
	};
	struct Entry { const char* mRemote; const char* mLocal; bool mbLocal; };
	const Entry entries[] = {
		{"127.0.0.1",		"127.0.0.1", true},		{"10.1.2.3",		"10.0.0.1", true},		{"192.168.1.5",		"192.168.1.2", true},
		{"172.16.0.1",		"10.0.0.1", true},		{"172.31.255.1",	"10.0.0.1", true},		{"169.254.3.4",		"169.254.1.1", true},
		{"203.0.113.7",		"203.0.113.7", true},	{"203.0.113.8",		"203.0.113.7", false},	{"8.8.8.8",			"192.168.1.2", false},
		{"172.15.0.1",		"10.0.0.1", false},		{"172.32.0.1",		"10.0.0.1", false},		{"192.169.1.1",		"192.168.1.2", false},
		{"100.64.0.1",		"10.0.0.1", false},		{"0.0.0.0",			"10.0.0.1", false},
		{"::1",				"::1", true},			{"fe80::1",			"fe80::2", true},		{"fd12:3456::1",	"2001:db8::1", true},
		{"2001:db8:1:2::9",	"2001:db8:1:2::1", true},						{"2001:db8:1:3::9",	"2001:db8:1:2::1", false},
		{"::ffff:10.0.0.1",	"2001:db8::1", true},	{"::ffff:8.8.8.8",	"::ffff:10.0.0.1", false},	{"::",			"::1", false}};
	for(const Entry& entry : entries)
	{
		const bool bLocal = App::IsLocalAddress(getAddress(entry.mRemote), getAddress(entry.mLocal));
		if( bLocal != entry.mbLocal ){
			printf("         Problem with address: %s (from %s)\n", entry.mRemote, entry.mLocal);
		}
		CHECK(bLocal == entry.mbLocal);
	}
	CHECK(!App::IsLocalAddress(sockaddr_storage(), sockaddr_storage()));
}

//=================================================================================================
// TESTS : Files received from a client
//=================================================================================================
#if SERVER_SENDFILE_ENABLED

// Send a file, and wait for the user to answer the dialog
void SendFileAndWait(FakeClient& client, const char* filename, const char* folder, const std::string& content = "Content")
{
	const int dialogCount = gSaveDialog.mCount;
	REQUIRE(client.SendFile(filename, folder, content));
	REQUIRE(ServerWaitUntil([&](){ return gSaveDialog.mCount > dialogCount; }));
}

void Test_File()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);

	std::string content;
	for(int i(0); i<100003; ++i){
		content.push_back(static_cast<char>(i*7));
	}
	SendFileAndWait(client, "Caf\xC3\xA9.bin", "Captures/Today", content);
	CHECK(gSaveDialog.mFilename == "Caf\xC3\xA9.bin");
	CHECK(gSaveDialog.mReceiveFolder == "Received");
	CHECK(gSaveDialog.mFolder == "Captures/Today");
	CHECK(gSaveDialog.mTitle.find("FakeClient") != std::string::npos);
	CHECK(FileRead("Saved.bin") == content);
	CHECK(FileRead("Saved.bin:Zone.Identifier").find("ZoneId=3") != std::string::npos); // Windows warns before running it

	// Smaller file replacing the first one, then empty one
	SendFileAndWait(client, "Small.bin", "", "Small");
	CHECK(FileRead("Saved.bin") == "Small");
	SendFileAndWait(client, "Empty.bin", "", "");
	CHECK(FileRead("Saved.bin").empty());

	// Client leaving right after sending its files
	const int dialogCount = gSaveDialog.mCount;
	REQUIRE(client.SendFile("First.bin", "", "First"));
	REQUIRE(client.SendFile("Last.bin", "", "Last"));
	REQUIRE(WaitUntil([](){ std::lock_guard<std::mutex> guard(GetServerClient().mPendingFilesLock); return GetServerClient().mPendingFiles.size() == 2; }));
	DisconnectClient(client);
	CHECK(gSaveDialog.mCount == dialogCount+2);
	CHECK(FileRead("Saved.bin") == "Last");
	ServerShutdown();
}

// Nothing is saved when canceled, and the user is not asked forever
void Test_FileCancel()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	gSaveDialog.mbAccept = false;
	SendFileAndWait(client, "File.bin", "");
	SendFileAndWait(client, "File.bin", "");
	gSaveDialog.mbAccept = true;
	SendFileAndWait(client, "File.bin", "", "Accepted");	// Accepting a file starts over
	CHECK(FileRead("Saved.bin") == "Accepted");
	gSaveDialog.mbAccept = false;
	for(int i(0); i<3; ++i){
		SendFileAndWait(client, "File.bin", "", "Canceled");
	}

	const int dialogCount = gSaveDialog.mCount;
	REQUIRE(client.SendFile("Refused.bin", "", "Refused"));
	REQUIRE(client.SendFrame(kColorA));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(gSaveDialog.mCount == dialogCount);
	CHECK(FileRead("Saved.bin") == "Accepted");

	// Asked again after a new connection
	DisconnectClient(client);
	ServerRunFrames(10);
	CHECK(GetLogCount("Refused file 'Refused.bin'") == 1);
	ConnectClient(client);
	SendFileAndWait(client, "File.bin", "");
	ServerShutdown();
}

// Only a limited number of files can wait on the user
void Test_FileFlood()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	for(int i(0); i<40; ++i){
		REQUIRE(client.SendFile("Flood.bin", "", "Flood"));
	}
	REQUIRE(client.SendName("Done"));
	REQUIRE(WaitUntil([](){ return !GetServerClient().mPendingClientNameIn.IsNull(); }));
	ServerRunFrames(50);
	CHECK(gSaveDialog.mCount == 16);
	ServerShutdown();
}

// Name and folder used by the dialog can't point outside of the server folder, or mislead the user
void Test_FileUnsafePath()
{
	const std::pair<const char*, const char*> filenames[] = {
		{"../../Up.txt",				"Up.txt"},			{"C:\\Windows\\System.ini",		"System.ini"},
		{"\\\\Computer\\Share\\a.txt",	"a.txt"},			{"file.txt:stream",				"file.txt_stream"},
		{"%USERNAME%.txt",				"_USERNAME_.txt"},	{"Line\nBreak\t.txt",			"Line_Break_.txt"},
		{"Fake\xE2\x80\xAEgpj.doc",		"Fake_gpj.doc"},	{"document.doc. . ",			"document.doc"},
		{"Folder/",						"Unnamed"},			{"..",							"Unnamed"}};
	const std::pair<const char*, bool> folders[] = {
		{"Captures", true},		{"Captures\\Sub/Folder/", true},	{"./Captures", true},	{"..Name", true},
		{"..", false},			{"Captures/../..", false},			{"Captures\\.. \\", false},	{"...", false},
		{"C:\\Windows", false},	{"C:", false},						{"/Root", false},		{"\\\\Computer\\Share", false},
		{"%TEMP%", false}};
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	for(const auto& filename : filenames)
	{
		SendFileAndWait(client, filename.first, "");
		if( gSaveDialog.mFilename != filename.second ){
			printf("         Problem with name: %s\n", filename.first);
		}
		CHECK(gSaveDialog.mFilename == filename.second);
	}
	for(const auto& folder : folders)
	{
		SendFileAndWait(client, "File.bin", folder.first);
		if( gSaveDialog.mFolder != (folder.second ? folder.first : "") ){
			printf("         Problem with folder: %s\n", folder.first);
		}
		CHECK(gSaveDialog.mFolder == (folder.second ? folder.first : ""));
	}

	ServerShutdown();
}

// Default folder is the one of the settings, followed by the client one. Leaves no empty folder behind
void Test_FileReceiveFolder()
{
	FolderStartup();
	auto isFolder = [](const std::wstring& path) {
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	};
	const std::wstring root		= App::ConvertToWide(gFolder.c_str());
	const std::wstring missing	= root + L"\\Missing";
	{
		// Absolute path, everything has to be created
		const App::ReceiveFolder folder((gFolder + "/Missing/Received\\").c_str(), "Captures//./Caf\xC3\xA9/");
		CHECK(folder.GetPath() == missing + L"\\Received\\Captures\\Caf\u00E9");
		CHECK(isFolder(folder.GetPath()));
	}
	CHECK(!isFolder(missing));
	{
		// Folders with something in them are kept, and used again
		const App::ReceiveFolder folder((gFolder + "\\Missing").c_str(), "Used");
		std::ofstream(folder.GetPath() + L"\\File.bin") << "Content";
	}
	{
		const App::ReceiveFolder folder((gFolder + "\\Missing").c_str(), "Used/Empty");
		CHECK(folder.GetPath() == missing + L"\\Used\\Empty");
	}
	CHECK(isFolder(missing + L"\\Used") && !isFolder(missing + L"\\Used\\Empty"));
	{
		// Stops before a client folder that can't be created
		const App::ReceiveFolder folder((gFolder + "\\Missing").c_str(), "Used/File.bin/Sub");
		CHECK(folder.GetPath() == missing + L"\\Used");
	}
	CHECK(DeleteFileW((missing + L"\\Used\\File.bin").c_str()));
	CHECK(RemoveDirectoryW((missing + L"\\Used").c_str()));
	CHECK(RemoveDirectoryW(missing.c_str()));

	// Default folder is gone once the dialog is closed, still able to save in it
	const uint8_t content[] = {'A', 'B'};
	std::string error;
	CHECK(App::HAL_SaveFile((gFolder + "\\Missing\\Used\\File.bin").c_str(), content, sizeof(content), error));
	CHECK(error.empty());
	CHECK(FileRead("Missing/Used/File.bin") == "AB");
	CHECK(DeleteFileW((missing + L"\\Used\\File.bin").c_str()));
	CHECK(RemoveDirectoryW((missing + L"\\Used").c_str()));
	CHECK(RemoveDirectoryW(missing.c_str()));

	// Relative to the executable (and not the current directory)
	std::wstring exeFolder(32768, 0);
	exeFolder.resize(GetModuleFileNameW(nullptr, &exeFolder[0], 32768));
	exeFolder.resize(exeFolder.find_last_of(L'\\'));
	const std::string relative		= "ServerUnitTest_" + std::to_string(GetCurrentProcessId());
	const std::wstring expected		= exeFolder + L"\\" + App::ConvertToWide(relative.c_str());
	{
		const App::ReceiveFolder folder(relative.c_str(), "");
		CHECK(folder.GetPath() == expected && isFolder(expected));
	}
	CHECK(!isFolder(expected));

	// Invalid setting never ends up in the executable folder
	const App::ReceiveFolder invalid("Invalid|Name", "");
	CHECK(!invalid.GetPath().empty() && invalid.GetPath() != exeFolder && isFolder(invalid.GetPath()));

	// Setting is saved, and never empty
	Config::Server::sFileReceiveFolder = "D:\\Caf\xC3\xA9";
	Config::Client::SaveAll();
	Config::Server::sFileReceiveFolder = "Other";
	Config::Client::LoadAll();
	CHECK(Config::Server::sFileReceiveFolder == "D:\\Caf\xC3\xA9");
	Config::Server::sFileReceiveFolder = "";
	Config::Client::SaveAll();
	Config::Client::LoadAll();
	CHECK(Config::Server::sFileReceiveFolder == "Received");
}

// User has to confirm a second time before saving a file that can run something
void Test_FileRisky()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	SendFileAndWait(client, "Macros.xlsm", "");
	CHECK(gSaveDialog.mWarningCount == 0);	// Renamed to 'Saved.bin' by the user

	int warningCount(0);
	for(const char* name : {"Saved.EXE", "Saved.dll", "Saved.jpg.exe", "Saved.exe. .", "Saved.Ps1", "Saved.lnk", "Saved.xlsm", "Saved.iso"})
	{
		gSaveDialog.mSavedName = name;
		GetServerClient().mFileCancelCount = 0;
		SendFileAndWait(client, "File.bin", "");
		if( gSaveDialog.mWarningCount != ++warningCount ){
			printf("         Problem with name: %s\n", name);
		}
		CHECK(gSaveDialog.mWarningCount == warningCount);
		CHECK(GetServerClient().mFileCancelCount == 1);
		CHECK(GetFileAttributesA(name) == INVALID_FILE_ATTRIBUTES);
	}

	gSaveDialog.mSavedName		= "Saved.EXE";
	gSaveDialog.mbAcceptWarning	= true;
	SendFileAndWait(client, "File.bin", "", "Confirmed");
	CHECK(FileRead("Saved.EXE") == "Confirmed");
	ServerShutdown();
}

// Every file received has its result in the log
void Test_FileLog()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	SendFileAndWait(client, "Good.bin", "", "Content");
	gSaveDialog.mSavedName	= "Shared";			// Can't replace a folder by a file
	SendFileAndWait(client, "Bad.bin", "", "Content");
	gSaveDialog.mSavedName	= "Saved.EXE";
	SendFileAndWait(client, "Risky.bin", "", "Content");
	gSaveDialog.mbAccept	= false;
	const int dialogCount	= gSaveDialog.mCount;
	for(const char* name : {"Cancel1.bin", "Cancel2.bin", "Late.bin"}){	// All received before the user cancels too many
		REQUIRE(client.SendFile(name, "", "Content"));
	}
	REQUIRE(WaitUntil([](){ std::lock_guard<std::mutex> guard(GetServerClient().mPendingFilesLock); return GetServerClient().mPendingFiles.size() == 3; }));
	DisconnectClient(client);
	ServerRunFrames(10);
	CHECK(gSaveDialog.mCount == dialogCount + 2);
	CHECK(GetLogCount("\tInfo\tReceived file '") == 6);
	CHECK(GetLogCount("\tInfo\tReceived file 'Good.bin' (7 bytes) from client") == 1);
	CHECK(GetLogCount("\tInfo\tSaved file 'Good.bin' (7 bytes) from client") == 1);
	CHECK(GetLogCount("\tError\tCould not save file 'Bad.bin' (7 bytes) from client") == 1);
	CHECK(GetLogCount("(code 5)") == 1);			// Access denied
	CHECK(GetLogCount("not saved: User declined the warning") == 1);
	CHECK(GetLogCount("not saved: File dialog was canceled") == 2);
	CHECK(GetLogCount("\tError\tRefused file 'Late.bin' (7 bytes)") == 1);
	ServerShutdown();
}

// Programs and scripts are refused without asking the user, even when a client tries to hide them
void Test_FileBlocked()
{
	std::string program(0x100, 0);
	program.replace(0, 2, "MZ");
	program[0x3C] = static_cast<char>(0x80);
	program.replace(0x80, 2, "PE");
	std::string text = "MZ is how this text starts, without being a program. It is long enough to have the position of a header.";
	const uint8_t* pProgram	= reinterpret_cast<const uint8_t*>(program.data());
	const uint8_t* pText	= reinterpret_cast<const uint8_t*>(text.data());
	CHECK(Internal::IsFileBlocked("Image.png", pProgram, program.size()));
	CHECK(!Internal::IsFileBlocked("Image.png", pProgram, 0x82));		// Header outside of the file
	CHECK(!Internal::IsFileBlocked("Image.png", pProgram, 2));
	CHECK(!Internal::IsFileBlocked("Text.txt", pText, text.size()));
	for(const char* name : {"", ".", "exe", "Folder.exe/File", "File.exe.txt", "File.executable", "File.VeryLongExtensionName", "File.txt", "File.zip"}){
		if( Internal::IsFileBlocked(name, nullptr, 0) ){
			printf("         Problem with name: %s\n", name);
		}
		CHECK(!Internal::IsFileBlocked(name, nullptr, 0));
	}

	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	int blockedCount(0);
	for(const char* name : {"Program.exe", "Script.BAT", "Photo.jpg.exe", "Program.exe. .", "Folder/Setup.msi", ".cmd", "Disk.iso", "Script.ps1"})
	{
		REQUIRE(client.SendFile(name, "", "Content"));
		REQUIRE(client.SendName(std::to_string(blockedCount++).c_str()));
		CHECK(ServerWaitUntil([&](){ return GetServerClient().mInfoName == std::to_string(blockedCount-1); }));
	}
	REQUIRE(client.SendFile("Renamed.png", "", program));
	SendFileAndWait(client, "File.txt", "", text);	// Others are still accepted
	CHECK(gSaveDialog.mCount == 1 && gSaveDialog.mFilename == "File.txt");
	CHECK(FileRead("Saved.bin") == text);
	DisconnectClient(client);
	ServerRunFrames(10);
	CHECK(GetLogCount("Refused file 'Script.BAT'") == 1);
	CHECK(GetLogCount("Refused file 'Renamed.png'") == 1);
	CHECK(GetLogCount("is always blocked") == blockedCount + 1);
	ServerShutdown();
}

// Files are only accepted from the local network
void Test_FileLocalNetwork()
{
	// A client sending a file without being allowed to
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	CHECK(GetServerClient().mFileSizeMaxMB > 0);
	GetServerClient().mFileSizeMaxMB = 0;
	REQUIRE(client.SendFile("File.bin", "", "Content"));
	REQUIRE(client.SendFrame(kColorA));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(gSaveDialog.mCount == 0);
	DisconnectClient(client);
	ServerRunFrames(10);
	CHECK(GetLogCount("Refused file 'File.bin'") == 1);
	ServerShutdown();
}

// A client ignoring the maximum size it received
void Test_FileSizeMax()
{
	const std::string content(1024*1024 + 1, 'x');
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	GetServerClient().mFileSizeMaxMB = 1;
	SendFileAndWait(client, "Max.bin", "", content.substr(1));
	CHECK(FileRead("Saved.bin").size() == content.size() - 1);

	// 1 more byte. Refused from its header, without waiting for the content
	REQUIRE(client.SendHeader(Internal::CmdHeader::eCommands::SendFile, static_cast<uint32_t>(Internal::GetCmdSize_SendFile(content.size()))));
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
	CHECK(gSaveDialog.mCount == 1);
	CHECK(GetLogCount("Received an invalid command size") == 1);
	ServerShutdown();
}

#endif // SERVER_SENDFILE_ENABLED

//=================================================================================================
// TESTS : Invalid data
//=================================================================================================

// Valid commands that a server has no use for, and commands that it doesn't know
void Test_InvalidCommand()
{
	FakeClient client, clientPartial;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	Internal::CmdInput cmdInput;
	Internal::CmdBackground cmdUnknown;
	cmdUnknown.mType = static_cast<Internal::CmdHeader::eCommands>(200);
	REQUIRE(client.Send(cmdInput));
	REQUIRE(client.Send(client.mVersion));
	REQUIRE(client.Send(cmdUnknown));
	REQUIRE(client.SendHeader(Internal::CmdHeader::eCommands::Count, sizeof(Internal::CmdHeader)));
	REQUIRE(client.SendFrame(kColorA));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));

	// Connection lost in the middle of a header, then in the middle of a command
	for(size_t size : {size_t(3), sizeof(Internal::CmdBackground)/2})
	{
		ConnectClientAt(clientPartial, 1);
		REQUIRE(clientPartial.SendData(&cmdUnknown, size));
		clientPartial.CloseConnection();
		CHECK(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsFree.load(); }));
	}
	REQUIRE(client.SendFrame(kColorB));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorB; }));
	ServerShutdown();
}

// Something else than a NetImgui client connecting to the server, or a client with an invalid version command
void Test_InvalidHandshake()
{
	const char request[] = "GET / HTTP/1.1\r\nHost: localhost\r\nUser-Agent: Something that is not a NetImgui client\r\nAccept: */*\r\n\r\n";
	Internal::CmdVersion versionTooBig;
	versionTooBig.mSize += 8; // Additional data is never sent
	const std::pair<const void*, size_t> requests[] = {{request, sizeof(request)}, {&versionTooBig, sizeof(versionTooBig)}};
	FakeClient client;
	FolderStartup();
	ServerStartup();
	for(const auto& data : requests)
	{
		FakeClient clientInvalid;
		REQUIRE(clientInvalid.ConnectSilent(Config::Server::sPort));
		REQUIRE(clientInvalid.SendData(data.first, data.second));
		CHECK(ServerWaitUntil([&](){ clientInvalid.Update(); return !clientInvalid.IsConnected(); }, 2000));
		CHECK(!GetServerClient().mbIsConnected);
	}
	ConnectClient(client);
	ServerShutdown();
}

// Connect a client sending something invalid: it must be disconnected, without the command being used.
// Checked before the server main loop is able to use the command, since the result would be unpredictable
template <typename TSend>
void CheckInvalidCommand(const char* description, const char* logReason, TSend sendCommand)
{
	FakeClient client;
	ConnectClient(client);
	sendCommand(client);
	const ServerClient& serverClient	= GetServerClient();
	const bool bRefused					= WaitUntil([&](){ return serverClient.mbIsReleased; }, 2000);
	const bool bUnused					=	serverClient.mPendingTextureReadIndex == serverClient.mPendingTextureWriteIndex &&
											serverClient.mPendingImguiDrawDataIn.IsNull() && serverClient.mPendingBackgroundIn.IsNull() &&
											serverClient.mPendingClipboardIn.IsNull() && serverClient.mPendingClientNameIn.IsNull();
	if( !bRefused || !bUnused ){
		printf("         Problem with: %s\n", description);
	}
	CHECK(bRefused);
	CHECK(bUnused);
	DisconnectClient(client);

	// Last entry of the log has the reason
	ServerRunFrames(10);
	const std::string& log		= GetLog();
	const std::string expected	= std::string("(FakeClient): Received an invalid ") + logReason + "\n";
	const bool bLogged			= log.size() > expected.size() && log.compare(log.size() - expected.size(), expected.size(), expected) == 0;
	if( !bLogged ){
		printf("         Problem with log of: %s\n%s", description, log.c_str());
	}
	CHECK(bLogged);
}

// Every type of command, without any content or claiming to be bigger than any valid command.
// The server must not wait for this data, or use the command
void Test_InvalidSize()
{
	const std::pair<const char*, Internal::CmdHeader::eCommands> types[] = {
		{"Texture",		Internal::CmdHeader::eCommands::Texture},		{"Input",		Internal::CmdHeader::eCommands::Input},
		{"DrawFrame",	Internal::CmdHeader::eCommands::DrawFrame},		{"Background",	Internal::CmdHeader::eCommands::Background},
		{"Clipboard",	Internal::CmdHeader::eCommands::Clipboard},		{"ClientName",	Internal::CmdHeader::eCommands::ClientName},
	#if SERVER_SENDFILE_ENABLED
		{"SendFile",	Internal::CmdHeader::eCommands::SendFile},
	#endif
	};
	FolderStartup();
	ServerStartup();
	for(const auto& type : types)
	{
		for(uint32_t claimedSize : {static_cast<uint32_t>(sizeof(Internal::CmdHeader)), 0xFFFFFFFFu})
		{
			const std::string description = std::string(type.first) + " command of size " + std::to_string(claimedSize);
			CheckInvalidCommand(description.c_str(), "command size", [&](FakeClient& client){ REQUIRE(client.SendHeader(type.second, claimedSize)); });
		}
	}
	ServerShutdown();
}

// Commands with a valid size, but a content that doesn't fit in it
void Test_InvalidContent()
{
	FolderStartup();
	ServerStartup();
	CheckInvalidCommand("Texture without all of its pixels", "texture", [](FakeClient& client)
	{
		Internal::CmdTexture cmdTexture;
		cmdTexture.mTextureClientID	= 1001;
		cmdTexture.mFormat			= static_cast<uint8_t>(NetImgui::eTexFormat::kTexFmtRGBA8);
		cmdTexture.mWidth			= 64;
		cmdTexture.mHeight			= 64;
		cmdTexture.mpTextureData.SetOff(sizeof(cmdTexture.mpTextureData));
		REQUIRE(client.Send(cmdTexture));
	});
	CheckInvalidCommand("Clipboard text outside of the command", "clipboard", [](FakeClient& client)
	{
		Internal::CmdClipboard cmdClipboard;
		cmdClipboard.mByteSize = 8;
		cmdClipboard.mContentUTF8.SetOff(1024*1024*1024);
		REQUIRE(client.Send(cmdClipboard));
	});
#if SERVER_SENDFILE_ENABLED
	CheckInvalidCommand("File data outside of the command", "file", [](FakeClient& client)
	{
		Internal::CmdSendFile cmdSendFile;
		Internal::StringCopy(cmdSendFile.mFilename, "File.bin");
		cmdSendFile.mFileSize = 1024;
		cmdSendFile.mpFileData.SetOff(sizeof(cmdSendFile.mpFileData));
		REQUIRE(client.Send(cmdSendFile));
	});
	CheckInvalidCommand("File name without an end", "file", [](FakeClient& client)
	{
		Internal::CmdSendFile cmdSendFile;
		memset(cmdSendFile.mFilename, 'A', sizeof(cmdSendFile.mFilename));
		cmdSendFile.mpFileData.SetOff(sizeof(cmdSendFile.mpFileData));
		REQUIRE(client.Send(cmdSendFile));
	});
	CHECK(gSaveDialog.mCount == 0);
#endif
	ServerShutdown();
}

Internal::ImguiDrawGroup& GetFirstGroup(Internal::CmdDrawFrame& frame)
{
	return *reinterpret_cast<Internal::ImguiDrawGroup*>(&frame+1);
}

// Data located at the offset, for a frame that is about to be sent
template <typename TData, typename TType>
TData* GetOffsetData(Internal::OffsetPointer<TType>& data)
{
	return reinterpret_cast<TData*>(reinterpret_cast<uint8_t*>(&data) + data.GetOff());
}

// Valid frame followed by a corrupted one, for each kind of value that the server relies on to access the frame data.
// To cover a new one, add an entry to the list
void Test_InvalidFrame()
{
	struct Corruption
	{
		const char*	mDescription;
		bool		mbCompressed;
		void		(*mpFrameModify)(Internal::CmdDrawFrame&);
	};
	const Corruption corruptions[] = {
		{"Frame totals not matching its content",		false,	[](Internal::CmdDrawFrame& frame){ frame.mTotalVerticeCount = frame.mTotalIndiceCount = 0; }},
		{"Draw using more indices than available",		false,	[](Internal::CmdDrawFrame& frame){ GetOffsetData<Internal::ImguiDraw>(GetFirstGroup(frame).mpDraws)->mIdxCount = 1000; }},
		{"Unaligned vertices",							false,	[](Internal::CmdDrawFrame& frame){ GetFirstGroup(frame).mpVertices.SetOff(GetFirstGroup(frame).mpVertices.GetOff() + 2); }},
		{"Compressed block skipping too much data",		true,	[](Internal::CmdDrawFrame& frame){ GetOffsetData<uint32_t>(GetFirstGroup(frame).mpIndices)[0] = 0xFFFFFFFF; }},
		{"Compressed block copying too much data",		true,	[](Internal::CmdDrawFrame& frame){ GetOffsetData<uint32_t>(GetFirstGroup(frame).mpIndices)[1] = 0xFFFFFFFF; }},
	};
	FolderStartup();
	ServerStartup();
	for(const Corruption& corruption : corruptions)
	{
		CheckInvalidCommand(corruption.mDescription, corruption.mbCompressed ? "compressed frame" : "frame", [&](FakeClient& client)
		{
			REQUIRE(client.SendFrame(kColorA));
			REQUIRE(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
			client.mpFrameModify = corruption.mpFrameModify;
			REQUIRE(client.SendFrame(kColorB, 0, corruption.mbCompressed));
		});
	}
	ServerShutdown();
}

//=================================================================================================
// TESTS : Real client with real server
// Both have their own Dear ImGui context. The server one is the current one between calls.
//=================================================================================================
static ImGuiContext* gpClientContext = nullptr;

template <typename TCall>
void ClientCall(TCall call)
{
	Internal::ScopedImguiContext scopedCtx(gpClientContext);
	call();
}

void EndToEndStartup()
{
	FolderStartup();
	ServerStartup();
	ImGuiContext* pServerContext = ImGui::GetCurrentContext();
	ClientStartup();
	gpClientContext = ImGui::GetCurrentContext();
	ImGui::SetCurrentContext(pServerContext);
}

void EndToEndShutdown()
{
	ImGuiContext* pServerContext = ImGui::GetCurrentContext();
	ImGui::SetCurrentContext(gpClientContext);
	ClientShutdown();
	ImGui::SetCurrentContext(pServerContext);
	ServerShutdown();
}

// Keep both the client and server running until the condition is true
template <typename TDraw, typename TCondition>
bool EndToEndWaitUntil(TDraw drawContent, TCondition condition, int timeoutMs = 5000)
{
	return ServerWaitUntil([&]()
	{
		ClientCall([&](){ TryDrawFrame(drawContent); });
		return condition();
	}, timeoutMs);
}

// Compare what the client has drawn, with what the server is about to display
bool IsFrameIdentical()
{
	const ImDrawList* pClientList(nullptr);
	ClientCall([&]()
	{
		const ImGuiWindow* pWindow	= ImGui::FindWindowByName("Test Window");
		pClientList					= pWindow ? pWindow->DrawList : nullptr;
	});
	const ImDrawData* pServerData	= GetServerClient().mpImguiDrawData;
	if( !pClientList || pClientList->VtxBuffer.empty() || !pServerData ){
		return false;
	}

	const ImDrawList* pServerList	= pServerData->CmdLists[0];
	bool bSame						= pServerList->VtxBuffer.Size == pClientList->VtxBuffer.Size && pServerList->IdxBuffer.Size == pClientList->IdxBuffer.Size;
	for(int i(0); bSame && i<pClientList->IdxBuffer.Size; ++i){
		bSame = pServerList->IdxBuffer[i] == pClientList->IdxBuffer[i];
	}
	for(int i(0); bSame && i<pClientList->VtxBuffer.Size; ++i)
	{
		const ImDrawVert& vtxClient = pClientList->VtxBuffer[i];
		const ImDrawVert& vtxServer = pServerList->VtxBuffer[i];
		bSame =	vtxServer.col == vtxClient.col &&
				fabsf(vtxServer.pos.x - vtxClient.pos.x) < 0.01f	&& fabsf(vtxServer.pos.y - vtxClient.pos.y) < 0.01f &&
				fabsf(vtxServer.uv.x - vtxClient.uv.x) < 0.0001f	&& fabsf(vtxServer.uv.y - vtxClient.uv.y) < 0.0001f;
	}
	return bSame;
}

// Compare the client font texture with the server copy of it
bool IsFontTextureIdentical()
{
	const ImTextureData* pClientTexture(nullptr);
	uint64_t clientTextureID(0);
	ClientCall([&]()
	{
		pClientTexture	= ImGui::GetIO().Fonts->TexData;
		clientTextureID	= Internal::ConvertToClientTexID(ImGui::GetIO().Fonts->TexRef);
	});
	auto texIt = GetServerClient().mTextureTable.find(clientTextureID);
	if( texIt == GetServerClient().mTextureTable.end() ){
		return false;
	}
	const ImTextureData& serverTexture = texIt->second->mTexData;
	REQUIRE(pClientTexture->Format == ImTextureFormat_RGBA32);
	return	serverTexture.Width == pClientTexture->Width && serverTexture.Height == pClientTexture->Height &&
			serverTexture.Pixels && memcmp(serverTexture.Pixels, pClientTexture->Pixels, static_cast<size_t>(pClientTexture->GetSizeInBytes())) == 0;
}

void EndToEndConnect()
{
	ClientCall([](){ NetImgui::ConnectToApp("RealClient", "127.0.0.1", Config::Server::sPort); });
	// The client connects on its own thread, the server window can take another frame to be drawn
	REQUIRE(EndToEndWaitUntil([](){ DrawWindow("Connect"); }, [](){ return GetServerClient().mbIsConnected && NetImgui::IsConnected() && IsWindowShown(GetServerClient().mWindowID); }));
}

void Test_EndToEndDisplay()
{
	EndToEndStartup();
	NetImgui::SetFocusOnConnect(true);
	EndToEndConnect();
	CHECK(strcmp(GetServerClient().mInfoName, "RealClient") == 0);
	CHECK(strcmp(NetImgui::GetServerName(), App::HAL_GetServerName()) == 0);
	CHECK(GetServerClient().mbFocusOnConnect);

	// Client draws with the size available on the server
	ImVec2 clientSize;
	CHECK(EndToEndWaitUntil([&](){ clientSize = ImGui::GetIO().DisplaySize; DrawWindow("Size"); }, [&]()
	{
		return GetServerClient().mAreaSizeX > 0 && clientSize.x == GetServerClient().mAreaSizeX && clientSize.y == GetServerClient().mAreaSizeY;
	}));

	// Frame content, with and without compression
	const NetImgui::eCompressionMode modes[] = {NetImgui::eCompressionMode::kForceDisable, NetImgui::eCompressionMode::kForceEnable, NetImgui::eCompressionMode::kForceDisable, NetImgui::eCompressionMode::kForceEnable};
	for(NetImgui::eCompressionMode mode : modes)
	{
		NetImgui::SetCompressionMode(mode);
		for(const char* text : {"First", "Something longer", "First", "0123456789"})
		{
			auto drawContent = [text](){ DrawWindow(text); };
			CHECK(EndToEndWaitUntil(drawContent, IsFrameIdentical));
			CHECK(EndToEndWaitUntil(drawContent, IsFontTextureIdentical));
		}
	}

	NetImgui::Disconnect();
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
	EndToEndConnect();
	CHECK(EndToEndWaitUntil([](){ DrawWindow("Again"); }, IsFrameIdentical));
	EndToEndShutdown();
}

// Server user clicking and typing in the client widgets
void Test_EndToEndInput()
{
	EndToEndStartup();
	EndToEndConnect();
	static char sText[64] = {};
	int clickCount(0), drawCount(0);
	bool bTextActive(false), bBackspaceDown(false);
	ImVec2 buttonPos, textPos;
	auto drawContent = [&]()
	{
		auto getItemCenter = [](){ return ImVec2((ImGui::GetItemRectMin().x+ImGui::GetItemRectMax().x)/2.f, (ImGui::GetItemRectMin().y+ImGui::GetItemRectMax().y)/2.f); };
		ImGui::SetNextWindowPos(ImVec2(50.f, 60.f));
		ImGui::SetNextWindowSize(ImVec2(400.f, 200.f));
		ImGui::Begin("Input Window", nullptr, ImGuiWindowFlags_NoSavedSettings);
		clickCount		+= ImGui::Button("Button", ImVec2(100.f, 40.f)) ? 1 : 0;
		buttonPos		= getItemCenter();
		ImGui::InputText("##Text", sText, sizeof(sText));
		textPos			= getItemCenter();
		bTextActive		= ImGui::IsItemActive();
		bBackspaceDown	= ImGui::IsKeyDown(ImGuiKey_Backspace);
		ImGui::End();
		++drawCount;
	};
	auto click = [&](const ImVec2& pos)
	{
		const ImVec2 areaPos = GetClientAreaPos();
		bool bDown(false);
		auto drawAndCheckMouse = [&](){ drawContent(); bDown = ImGui::IsMouseDown(0); };
		ImGui::GetIO().AddMousePosEvent(areaPos.x + pos.x, areaPos.y + pos.y);
		ImGui::GetIO().AddMouseButtonEvent(0, true);
		CHECK(EndToEndWaitUntil(drawAndCheckMouse, [&](){ return bDown; }));
		ImGui::GetIO().AddMouseButtonEvent(0, false);
		CHECK(EndToEndWaitUntil(drawAndCheckMouse, [&](){ return !bDown; }));
	};

	// Dear ImGui selects the first item of a new window on its 2nd frame, and cancels a click on this item received
	// during that same frame. Wait for it to be over, otherwise the first click can be lost when running slowly
	REQUIRE(EndToEndWaitUntil(drawContent, [&](){ return drawCount >= 2 && GetServerClient().mpImguiDrawData; }));
	for(int i(1); i<=3; ++i)
	{
		click(buttonPos);
		CHECK(EndToEndWaitUntil(drawContent, [&](){ return clickCount == i; }));
	}

	click(textPos);
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return bTextActive; }));
	ImGui::GetIO().AddInputCharactersUTF8("Hello \xC3\xA9!");
	CHECK(EndToEndWaitUntil(drawContent, [](){ return strcmp(sText, "Hello \xC3\xA9!") == 0; }));
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Backspace, true);
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return bBackspaceDown; }));
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Backspace, false);
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return !bBackspaceDown; }));
	CHECK(strcmp(sText, "Hello \xC3\xA9") == 0);
	CHECK(clickCount == 3);
	EndToEndShutdown();
}

#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
void Test_EndToEndClipboard()
{
	EndToEndStartup();
	EndToEndConnect();
	std::string clientText;
	auto drawContent = [&](){ const char* text = ImGui::GetClipboardText(); clientText = text ? text : ""; };

	gClipboard			= "From server \xC3\xA9";
	gbClipboardUpdated	= true;
	const ImVec2 areaPos = GetClientAreaPos();
	MouseClick(ImVec2(areaPos.x + 100.f, areaPos.y + 100.f));
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return clientText == "From server \xC3\xA9"; }));

	bool bCopied(false);
	CHECK(EndToEndWaitUntil([&](){ if( !bCopied ){ ImGui::SetClipboardText("From client \xC3\xA9"); bCopied = true; } }, [](){ return gClipboard == "From client \xC3\xA9"; }));
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return clientText == "From client \xC3\xA9"; }));
	EndToEndShutdown();
}
#endif

#if SERVER_SENDFILE_ENABLED
void Test_EndToEndFile()
{
	const std::string content(3000001, 'x');
	EndToEndStartup();
	CHECK(!NetImgui::SendFile("File.bin", "", content.data(), content.size()));	// Not connected
	EndToEndConnect();
	auto drawContent = [](){ DrawWindow("File"); };
	CHECK(!NetImgui::SendFile(nullptr, "", content.data(), content.size()));
	CHECK(!NetImgui::SendFile("", "", content.data(), content.size()));
	CHECK(!NetImgui::SendFile("File.bin", "", nullptr, 1));
	CHECK(!NetImgui::SendFile("Program.exe", "", content.data(), content.size()));	// Blocked type
	CHECK(!NetImgui::SendFile("File.bin", "", content.data(), static_cast<size_t>(NETIMGUI_SENDFILE_SIZE_MAX_MB*Internal::kMegabyte) + 1));
	CHECK(!NetImgui::SendFile(std::string(256, 'A').c_str(), "", content.data(), content.size()));

	CHECK(NetImgui::SendFile("First.bin", nullptr, "First", 5));
	CHECK(NetImgui::SendFile("Second.bin", "Folder", content.data(), content.size()));
	CHECK(EndToEndWaitUntil(drawContent, [](){ return gSaveDialog.mCount == 2; }));
	CHECK(gSaveDialog.mFilename == "Second.bin" && gSaveDialog.mFolder == "Folder");
	CHECK(FileRead("Saved.bin") == content);
	CHECK(EndToEndWaitUntil(drawContent, IsFrameIdentical));

	// Disconnecting before everything is sent
	for(int i(0); i<8; ++i){
		CHECK(NetImgui::SendFile("Lost.bin", "", content.data(), content.size()));
	}
	NetImgui::Disconnect();
	CHECK(NetImgui::gpClientInfo->mSendFilePending.empty());
	CHECK(!NetImgui::SendFile("File.bin", "", content.data(), content.size()));
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsFree.load(); }));
	EndToEndShutdown();
}
#endif

void Test_EndToEndBackground()
{
	EndToEndStartup();
	EndToEndConnect();
	CHECK(EndToEndWaitUntil([](){ DrawWindow("Background"); }, IsFrameIdentical));

	const std::vector<uint32_t> pixels(8*8, kColorB);
	NetImgui::SendDataTexture(static_cast<ImTextureID>(kBackgroundTexID), const_cast<uint32_t*>(pixels.data()), 8, 8, NetImgui::eTexFormat::kTexFmtRGBA8);
	CHECK(EndToEndWaitUntil([](){ DrawWindow("Background"); }, []()
	{
		auto texIt = GetServerClient().mTextureTable.find(kBackgroundTexID);
		return texIt != GetServerClient().mTextureTable.end() && texIt->second->mTexData.Status == ImTextureStatus_OK;
	}));
	NetImgui::SetBackground(kBackgroundColor, kBackgroundTint, static_cast<ImTextureID>(kBackgroundTexID));
	CHECK(EndToEndWaitUntil([](){ DrawWindow("Background"); }, IsBackgroundTextureDrawn));
	CHECK(memcmp(GetServerClient().mBGSettings.mClearColor, &kBackgroundColor, sizeof(kBackgroundColor)) == 0);
	EndToEndShutdown();
}

void Test_EndToEndConnectOut()
{
	EndToEndStartup();
	const uint32_t port = GetFreePort();
	ClientCall([port](){ NetImgui::ConnectFromApp("RealClient", port); });
	AddClientConfig(port, false);
	for(int i(0); i<2; ++i)
	{
		Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
		REQUIRE(EndToEndWaitUntil([](){ DrawWindow("Local"); }, [](){ return GetServerClient().mbIsConnected && NetImgui::IsConnected(); }));
		CHECK(EndToEndWaitUntil([](){ DrawWindow("Remote"); }, IsFrameIdentical));
		GetServerClient().mbDisconnectPending = true;
		CHECK(EndToEndWaitUntil([](){ DrawWindow("Local"); }, [](){ return GetServerClient().mbIsFree && !NetImgui::IsConnected(); }));
	}
	EndToEndShutdown();
}

// Real client whose tab was closed, reconnected automatically while another client stays connected
// with the same configuration. Client never stops listening, and nothing skips the connection delay
void Test_EndToEndAutoReconnect()
{
	FakeClient clientOther;
	EndToEndStartup();
	const uint32_t port		= GetFreePort();
	auto drawContent		= [](){ DrawWindow("Reconnect"); };
	auto isConnected		= [](){ return GetServerClient().mbIsConnected && NetImgui::IsConnected(); };
	ClientCall([port](){ REQUIRE(NetImgui::ConnectFromApp("RealClient", port)); });
	AddClientConfig(port, true);
	REQUIRE(EndToEndWaitUntil(drawContent, isConnected));

	clientOther.mPort		= port + 1;
	REQUIRE(clientOther.Listen());
	SkipConnectDelay();
	REQUIRE(clientOther.AcceptAndHandshake());
	REQUIRE(EndToEndWaitUntil(drawContent, [](){ return ServerClient::Get(1).mbIsConnected; }));

	SelectClient(0);
	ClickTabClose(0);
	ClickItem("Confirmation##DEL", {"Yes"});
	REQUIRE(EndToEndWaitUntil(drawContent, [](){ return GetServerClient().mbIsFree && !NetImgui::IsConnected(); }));
	CHECK(!EndToEndWaitUntil(drawContent, isConnected, 3000)); // Leaves time to see that it was disconnected
	CHECK(EndToEndWaitUntil(drawContent, isConnected, 10000));
	CHECK(GetServerClient().mConnectPort == static_cast<int>(port));
	CHECK(ServerClient::Get(1).mbIsConnected);
	EndToEndShutdown();
}

//=================================================================================================
// TESTS : Connections, client entries and settings
//=================================================================================================

// A connection that never answers must not prevent others from connecting
void Test_SilentConnection()
{
	FakeClient clientSilent, clientValid;
	FolderStartup();
	ServerStartup();
	REQUIRE(clientSilent.ConnectSilent(Config::Server::sPort));
	REQUIRE(clientSilent.Receive(clientSilent.mServerVersion)); // Server is now waiting on our answer
	REQUIRE(clientValid.ConnectSilent(Config::Server::sPort));
	CHECK(clientValid.Handshake(8000)); // Leaves time for a 5 seconds timeout on the silent connection
	ServerShutdown();
}

// A connection that never answers must not prevent the server from closing
void Test_SilentConnectionShutdown()
{
	static std::atomic_bool sbShutdownDone(false);
	FakeClient clientSilent;
	FolderStartup();
	ServerStartup();
	REQUIRE(clientSilent.ConnectSilent(Config::Server::sPort));
	REQUIRE(clientSilent.Receive(clientSilent.mServerVersion));
	std::thread([](){ NetImguiServer::Network::Shutdown(); sbShutdownDone = true; }).detach();
	CHECK(WaitUntil([](){ return sbShutdownDone.load(); }, 3000));
}

// New client using the entry of a previous one: must behave like the first connection to the server,
// without anything left from the previous client
void Test_ClientEntryReuse()
{
	FakeClient clientPrev, client;
	const std::string clipboard	= NETIMGUI_SERVER_CLIPBOARD_ENABLED ? "Initial" : "";
	gClipboard			= "Initial";
	gbClipboardUpdated	= true;

	// Previous client with everything different from the default values
	SetClientBGRA(clientPrev);
	InputStartup(clientPrev);
	REQUIRE(clientPrev.SendFrame(kColorA));
	REQUIRE(clientPrev.SendBackground(kBackgroundColor, kBackgroundTint, Internal::CmdBackground::kDefaultTexture));
	ImGui::GetIO().AddMouseWheelEvent(-1.f, 2.f);
	REQUIRE(ServerWaitUntil([&]()
	{
		clientPrev.Update();
		return	clientPrev.mClipboard == clipboard && clientPrev.mInput.mMouseWheelVert == 2.f && GetFrameColor() == kColorA_BGRA &&
				memcmp(GetServerClient().mBGSettings.mClearColor, &kBackgroundColor, sizeof(kBackgroundColor)) == 0;
	}));

	// Connection lost with some text still waiting to be sent, since it needs more than 1 input command
	for(int i(0); i<1000; ++i){
		ImGui::GetIO().AddInputCharacter('a');
	}
	ServerFrame();
	DisconnectClient(clientPrev);

	ConnectClient(client);
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mInputCount > 3; }));
	CHECK(client.mClipboard.empty());
	CHECK(client.mInputText.empty());
	CHECK(client.mInput.mMouseWheelVert == 0.f && client.mInput.mMouseWheelHoriz == 0.f);
	CHECK(memcmp(GetServerClient().mBGSettings.mClearColor, Internal::CmdBackground().mClearColor, sizeof(kBackgroundColor)) == 0);
	CHECK(GetFrameColor() == 0);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() != 0; }));
	CHECK(GetFrameColor() == kColorA);
	ServerShutdown();
}

// Renaming a client must keep the same window (or it gets undocked), with and without a client config,
// even with the longest names possible
void Test_Rename()
{
	FakeClient clients[2];
	FolderStartup();
	ServerStartup();
	ConnectClient(clients[0]);

	REQUIRE(clients[1].Listen());
	AddClientConfig(clients[1].mPort, false);
	Config::Client config			= GetClientConfig();
	const std::string configName	= std::string(sizeof(config.mClientName)-1, 'c');
	const std::string longestName	= std::string(sizeof(Internal::CmdClientName::mClientName)-1, 'n');
	Internal::StringCopy(config.mClientName, configName.c_str());
	Config::Client::SetConfig(config);
	Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
	REQUIRE(clients[1].AcceptAndHandshake());
	REQUIRE(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsConnected; }));

	for(uint32_t i(0); i<2; ++i)
	{
		const ServerClient& serverClient	= ServerClient::Get(i);
		const ImGuiID windowID				= ImHashStr(serverClient.mWindowID);
		for(const std::string& name : {std::string("Renamed"), longestName})
		{
			REQUIRE(clients[i].SendName(name.c_str()));
			CHECK(ServerWaitUntil([&](){ return name == serverClient.mInfoName; }));
			CHECK(ImHashStr(serverClient.mWindowID) == windowID);
		}
	}
	ServerShutdown();
}

// Previous port must be closed after changing it
void Test_PortChange()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	const uint32_t portPrev	= Config::Server::sPort;
	const uint32_t portNew	= GetFreePort();
	REQUIRE(portNew != portPrev);
	Config::Server::sPort	= portNew;
	REQUIRE(WaitUntil([&](){ return client.ConnectSilent(portNew); }));
	REQUIRE(client.Handshake());
	FakeClient clientPrev;
	CHECK(!clientPrev.ConnectSilent(portPrev));
	ServerShutdown();
}

// All settings must go to the second file when the first one is read only
void Test_ConfigReadOnly()
{
	FolderStartup();
	ContextStartup();
	Config::Client::SaveAll();
	REQUIRE(FileRead("netImgui.cfg").find("ServerPort") != std::string::npos);
	REQUIRE(SetFileAttributesA("netImgui.cfg", FILE_ATTRIBUTE_READONLY));
	Config::Client::SaveAll();
	REQUIRE(!FileRead("netImgui_2.cfg").empty());
	CHECK(FileRead("netImgui_2.cfg").find("ServerPort") != std::string::npos);
}

// Custom background picture of the server, in a format without alpha channel
void Test_BackgroundPicture()
{
	constexpr uint32_t kSize		= 8;
	constexpr uint32_t kDataSize	= kSize*kSize*3;
	FolderStartup();

	// Create a 24 bits BMP. Picture loader ignores the file extension, and BMP needs no compression
	std::vector<uint8_t> file;
	auto add16	= [&file](uint32_t value){ file.push_back(static_cast<uint8_t>(value)); file.push_back(static_cast<uint8_t>(value >> 8)); };
	auto add32	= [&add16](uint32_t value){ add16(value & 0xFFFF); add16(value >> 16); };
	file.push_back('B'); file.push_back('M');
	add32(54 + kDataSize); add32(0); add32(54);								// File header
	add32(40); add32(kSize); add32(kSize); add16(1); add16(24);				// Picture header
	add32(0); add32(kDataSize); add32(2835); add32(2835); add32(0); add32(0);
	for(uint32_t i(0); i<kSize*kSize; ++i){
		file.push_back(30); file.push_back(20); file.push_back(10);			// Blue, Green, Red
	}
	std::ofstream("Background.png", std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));

	ServerStartup();
	const App::ServerTexture* pTexture = NetImguiServer::UI::GetBackgroundTexture();
	REQUIRE(pTexture && pTexture->mTexData.Pixels);
	REQUIRE(pTexture->mTexData.Width == static_cast<int>(kSize) && pTexture->mTexData.Height == static_cast<int>(kSize));
	const ImU32* pPixels = reinterpret_cast<const ImU32*>(pTexture->mTexData.Pixels);
	for(uint32_t i(0); i<kSize*kSize; ++i){
		CHECK(pPixels[i] == IM_COL32(10, 20, 30, 255));
	}
	ServerShutdown();
}

//=================================================================================================
// LIST OF TESTS
//=================================================================================================
const Test kTests[] =
{
	{"Connect",						Test_Connect,						"Accept a client, exchange names and ask it to draw with the available size", kExit_Success},
	{"Reconnect",					Test_Reconnect,						"Client can connect again after being lost", kExit_Success},
	{"WrongVersion",				Test_WrongVersion,					"Client with an incompatible version is refused", kExit_Success},
	{"Frame",						Test_Frame,							"Display what the client has drawn", kExit_Success},
	{"Compression",					Test_Compression,					"Display compressed frames, and ask for an uncompressed one after missing a frame", kExit_Success},
	{"Texture",						Test_Texture,						"Create, update, use and destroy client textures", kExit_Success},
	{"ColorFormat",					Test_ColorFormat,					"Colors are converted for a client with a different color format", kExit_Success},
	{"ConfigClients",				Test_ConfigClients,					"Client configurations are the same after saving and loading them", kExit_Success},
	{"ConfigInvalidType",			Test_ConfigInvalidType,				"Settings of the wrong type are replaced by their default value", kExit_Success},
	{"InputMouse",					Test_InputMouse,					"Mouse position, buttons and wheel are sent to the client", kExit_Success},
	{"InputKeys",					Test_InputKeys,						"Every key, modifier and gamepad stick is sent as the right one", kExit_Success},
	{"InputText",					Test_InputText,						"Text of any length is sent in order, without losing any character", kExit_Success},
#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
	{"Clipboard",					Test_Clipboard,						"Clipboard is shared both ways with the client in use", kExit_Success},
	{"ClipboardTabs",				Test_ClipboardTabs,					"Clipboard follows the user from a client to another, without losing anything", kExit_Success},
	{"ClipboardPasteOrder",			Test_ClipboardPasteOrder,			"Clipboard is received before the input pasting it", kExit_Success},
	{"ClipboardPrivacy",			Test_ClipboardPrivacy,				"Clipboard is only shared with the client in use", kExit_Success},
#else
	{"ClipboardDisabled",			Test_ClipboardDisabled,				"Clipboard isn't used when disabled in the build settings", kExit_Success},
#endif
	{"Background",					Test_Background,					"Client background is displayed, and follows changes to its texture", kExit_Success},
	{"ConnectOut",					Test_ConnectOut,					"Connect to a client only on request", kExit_Success},
	{"ConnectOutAuto",				Test_ConnectOutAuto,				"Connect to a client automatically, even after a disconnect by the user", kExit_Success},
	{"ConnectOutRefused",			Test_ConnectOutRefused,				"Report why a client refused the connection, and take it over on request", kExit_Success},
	{"ConnectOutNextPort",			Test_ConnectOutNextPort,			"Find a client using one of the next ports", kExit_Success},
	{"ConnectOutSamePort",			Test_ConnectOutSamePort,			"Connect to several clients that started with the same port, using 1 configuration", kExit_Success},
	{"ConnectOutAlternate",			Test_ConnectOutAlternate,			"Each configuration connects to its own port first, without being slowed down by the others", kExit_Success},
	{"ConnectIPv6",					Test_ConnectIPv6,					"Connect both ways over IPv6, while still accepting IPv4", kExit_Success},
	{"MultipleClients",				Test_MultipleClients,				"Clients never affect the content of each other", kExit_Success},
	{"MultipleClientsInput",		Test_MultipleClientsInput,			"Only the selected client receives the inputs", kExit_Success},
	{"ServerFull",					Test_ServerFull,					"Clients over the limit are refused, until there is room for them", kExit_Success},
	{"ConnectSelection",			Test_ConnectSelection,				"New client is only selected when first, or asking for it", kExit_Success},
	{"LocalNetwork",				Test_LocalNetwork,					"Addresses of the local network are recognized", kExit_Success},
	{"LogWindow",					Test_LogWindow,						"Log can be copied, and drops its oldest entries", kExit_Success},
	{"LogAutoConnect",				Test_LogAutoConnect,				"Repeated failures of auto connect are only logged once", kExit_Success},
	{"LogServerPort",				Test_LogServerPort,					"Log client configurations using the server port", kExit_Success},
	{"LogSettings",					Test_LogSettings,					"Log settings that can't be read or saved", kExit_Success},
	{"WindowClose",					Test_WindowClose,					"Closing a client window disconnects it, after a confirmation", kExit_Success},
	{"WindowPlacement",				Test_WindowPlacement,				"Main window placement is saved, and always usable", kExit_Success},
#if NETIMGUI_SERVER_APPROVAL_ENABLED
	{"Approval",					Test_Approval,						"Unknown clients need to be accepted by the user, once per address", kExit_Success},
	{"ApprovalWaiting",				Test_ApprovalWaiting,				"Clients waiting for an answer are limited, and never block the others or shutdown", kExit_Success},
	{"ApprovalConfig",				Test_ApprovalConfig,				"Clients reached with a configuration are accepted without asking", kExit_Success},
#endif
	{"MenuSettings",				Test_MenuSettings,					"Settings can be changed or canceled from the menu", kExit_Success},
	{"MenuClients",					Test_MenuClients,					"Client configurations can be added, edited, used and deleted from the menu", kExit_Success},
	{"MenuClientsConnected",		Test_MenuClientsConnected,			"Client configuration can still be used, edited and deleted while connected", kExit_Success},
#if SERVER_SENDFILE_ENABLED
	{"File",						Test_File,							"Files of a client are saved where the user asked, even when the client is gone", kExit_Success},
	{"FileCancel",					Test_FileCancel,					"Canceled files are not saved, and user stops being asked after a few", kExit_Success},
	{"FileFlood",					Test_FileFlood,						"Client sending too many files has the last ones refused", kExit_Success},
	{"FileUnsafePath",				Test_FileUnsafePath,				"Client can only suggest a safe filename, in a folder of the server", kExit_Success},
	{"FileReceiveFolder",			Test_FileReceiveFolder,				"Default folder combines the setting and client one, without leaving empty folders", kExit_Success},
	{"FileRisky",					Test_FileRisky,						"Files that can run something need another confirmation", kExit_Success},
	{"FileLog",						Test_FileLog,						"Files received and their results are logged", kExit_Success},
	{"FileBlocked",					Test_FileBlocked,					"Programs and scripts are always refused", kExit_Success},
	{"FileSizeMax",					Test_FileSizeMax,					"Files bigger than the maximum size of the server are refused", kExit_Success},
	{"FileLocalNetwork",			Test_FileLocalNetwork,				"Files are refused from outside of the local network", kExit_Success},
	{"EndToEndFile",				Test_EndToEndFile,					"Client can send files to the server, only while connected", kExit_Success},
#endif
	{"InvalidCommand",				Test_InvalidCommand,				"Unexpected commands are ignored, and interrupted ones only affect their client", kExit_Success},
	{"InvalidHandshake",			Test_InvalidHandshake,				"Invalid connections are closed, without affecting the next ones", kExit_Success},
	{"InvalidSize",					Test_InvalidSize,					"Client sending a command with an impossible size is disconnected", kExit_Success},
	{"InvalidContent",				Test_InvalidContent,				"Client sending a command with data outside of it is disconnected", kExit_Success},
	{"InvalidFrame",				Test_InvalidFrame,					"Client sending a corrupted frame is disconnected", kExit_Success},
	{"EndToEndDisplay",				Test_EndToEndDisplay,				"Server displays exactly what the client has drawn, compressed or not", kExit_Success},
	{"EndToEndInput",				Test_EndToEndInput,					"Server user can click and type in the client widgets", kExit_Success},
#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
	{"EndToEndClipboard",			Test_EndToEndClipboard,				"Clipboard is shared between client and server", kExit_Success},
#endif
	{"EndToEndBackground",			Test_EndToEndBackground,			"Client background is displayed by the server", kExit_Success},
	{"EndToEndConnectOut",			Test_EndToEndConnectOut,			"Server can connect to a waiting client, several times", kExit_Success},
	{"EndToEndAutoReconnect",		Test_EndToEndAutoReconnect,			"Client is reconnected automatically after closing its tab, while another one stays connected", kExit_Success},
	{"SilentConnection",			Test_SilentConnection,				"Connection that never answers does not block the other ones", kExit_Success},
	{"SilentConnectionShutdown",	Test_SilentConnectionShutdown,		"Connection that never answers does not block the shutdown", kExit_Success},
	{"ClientEntryReuse",			Test_ClientEntryReuse,				"New client gets nothing left from the previous one", kExit_Success},
	{"Rename",						Test_Rename,						"Renamed client keeps the same window", kExit_Success},
	{"PortChange",					Test_PortChange,					"Changing the port opens the new one and closes the previous one", kExit_Success},
	{"ConfigReadOnly",				Test_ConfigReadOnly,				"Settings are saved in a second file when the first one is read only", kExit_Success},
	{"BackgroundPicture",			Test_BackgroundPicture,				"Custom background picture is loaded with the right colors", kExit_Success},
};

} // namespace NetImguiTest

int main(int argc, char** argv)
{
	return NetImguiTest::UnitTestMain(argc, argv, NetImguiTest::kTests);
}
