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
#include "Win32DX11/NetImguiServer_HAL_win32.cpp"
#undef HAL_Startup
#undef HAL_GetUserSettingFolder
#undef HAL_GetClipboardUpdated

//=================================================================================================
// Replacement for platform specific functions of the server
//=================================================================================================
namespace NetImguiTest
{
	static std::string	gFolder;
	static std::string	gClipboard;						// Clipboard content on the server
	static bool			gbClipboardUpdated = false;		// Set to true after modifying 'gClipboard' directly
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
	const char* files[] = {"netImgui.cfg", "netImgui_2.cfg", "Background.png", "Shared\\netImgui.cfg"};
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

	// Use
	REQUIRE(client.SendFrame(kColorA, kTexID));
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(GetServerClient().mpImguiDrawData->CmdLists[0]->CmdBuffer[0].TexRef._TexData == &findTexture()->mTexData);

	// Destroy, with the resource kept until a new frame stops using it
	REQUIRE(client.SendTexture(kTexID, Internal::CmdTexture::eType::Destroy, 0, 0));
	CHECK(ServerWaitUntil([&](){ return findTexture() == nullptr; }));
	REQUIRE(client.SendFrame(kColorB));
	CHECK(ServerWaitUntil([&](){ return App::gServerTextures.Size == textureCount; }));
	ServerShutdown();
}

// Client using BGRA colors, converted by the server
void ConnectClientBGRA(FakeClient& client)
{
	client.mVersion.mRGBA32_R_Shift = IM_COL32_B_SHIFT;
	client.mVersion.mRGBA32_B_Shift = IM_COL32_R_SHIFT;
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
}

void Test_ColorFormat()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClientBGRA(client);
	CHECK(ServerWaitUntil([](){ return GetFrameColor() == 0xFF332211; }));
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
	const std::vector<uint16_t> text = {'H', 'e', 0x00E9, 0x3042, '!'};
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
void Test_Clipboard()
{
	FakeClient client, clientOther;
	FolderStartup();
	ServerStartup();
	gClipboard			= "Initial";
	gbClipboardUpdated	= true;
	ConnectClient(client);
	CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == "Initial"; }));

	// Current content is sent to a new client, even when it didn't change since
	REQUIRE(clientOther.Connect(Config::Server::sPort));
	CHECK(ServerWaitUntil([&](){ clientOther.Update(); return clientOther.mClipboard == "Initial"; }));
	clientOther.CloseConnection();
	REQUIRE(ServerWaitUntil([](){ return ServerClient::Get(1).mbIsFree.load(); }));

	const std::string texts[] = {"Text \xC3\xA9", std::string(200000, 'x'), "End"};
	for(const std::string& text : texts)
	{
		REQUIRE(client.SendClipboard((text + " from client").c_str()));
		CHECK(ServerWaitUntil([&](){ client.Update(); return gClipboard == text + " from client"; }));

		gClipboard			= text + " from server";
		gbClipboardUpdated	= true;
		CHECK(ServerWaitUntil([&](){ client.Update(); return client.mClipboard == text + " from server"; }));
	}
	ServerShutdown();
}

// Current content is also sent to a client using the entry of a previous client
void Test_SlotReuseClipboard()
{
	FakeClient client1, client2;
	FolderStartup();
	ServerStartup();
	gClipboard			= "Initial";
	gbClipboardUpdated	= true;
	ConnectClient(client1);
	REQUIRE(ServerWaitUntil([&](){ client1.Update(); return client1.mClipboard == "Initial" && client1.mInputCount > 1; }));
	DisconnectClient(client1);
	ConnectClient(client2);
	CHECK(ServerWaitUntil([&](){ client2.Update(); return client2.mClipboard == "Initial"; }, 2000));
	ServerShutdown();
}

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
	REQUIRE(client.SendTexture(kBackgroundTexID, Internal::CmdTexture::eType::Create, kColorB, 8));
	REQUIRE(ServerWaitUntil([]()
	{
		auto texIt = GetServerClient().mTextureTable.find(kBackgroundTexID);
		return texIt != GetServerClient().mTextureTable.end() && texIt->second->mTexData.Status == ImTextureStatus_OK;
	}));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(!IsBackgroundTextureDrawn());

	REQUIRE(client.SendBackground(kBackgroundColor, kBackgroundTint, kBackgroundTexID));
	CHECK(ServerWaitUntil(IsBackgroundTextureDrawn));
	CHECK(memcmp(GetServerClient().mBGSettings.mClearColor, &kBackgroundColor, sizeof(kBackgroundColor)) == 0);

	// Back to no texture
	REQUIRE(client.SendBackground(kBackgroundColor, kBackgroundTint, Internal::CmdBackground::kDefaultTexture));
	CHECK(ServerWaitUntil([](){ return !IsBackgroundTextureDrawn(); }));

	// Settings must not stay for the next client
	DisconnectClient(client);
	FakeClient clientNext;
	ConnectClient(clientNext);
	REQUIRE(clientNext.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	CHECK(memcmp(GetServerClient().mBGSettings.mClearColor, Internal::CmdBackground().mClearColor, sizeof(kBackgroundColor)) == 0);
	ServerShutdown();
}

// Texture and background using it, both received between 2 server frames
void Test_BackgroundNewTexture()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));

	ServerClient& serverClient = GetServerClient();
	REQUIRE(client.SendTexture(kBackgroundTexID, Internal::CmdTexture::eType::Create, kColorB, 8));
	REQUIRE(client.SendBackground(kBackgroundColor, kBackgroundTint, kBackgroundTexID));
	REQUIRE(WaitUntil([&](){ return serverClient.mPendingTextureReadIndex != serverClient.mPendingTextureWriteIndex && !serverClient.mPendingBackgroundIn.IsNull(); }));
	CHECK(ServerWaitUntil(IsBackgroundTextureDrawn, 2000));
	ServerShutdown();
}

// Texture used by the background, created again with the same id
void Test_BackgroundReplacedTexture()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(client.SendTexture(kBackgroundTexID, Internal::CmdTexture::eType::Create, kColorB, 8));
	REQUIRE(client.SendBackground(kBackgroundColor, kBackgroundTint, kBackgroundTexID));
	REQUIRE(ServerWaitUntil(IsBackgroundTextureDrawn));

	const App::ServerTexture* pPrevious = GetServerClient().mTextureTable.find(kBackgroundTexID)->second;
	REQUIRE(client.SendTexture(kBackgroundTexID, Internal::CmdTexture::eType::Create, kColorA, 16));
	REQUIRE(ServerWaitUntil([&]()
	{
		auto texIt = GetServerClient().mTextureTable.find(kBackgroundTexID);
		return texIt != GetServerClient().mTextureTable.end() && texIt->second != pPrevious;
	}));
	CHECK(ServerWaitUntil(IsBackgroundTextureDrawn, 2000));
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
		CHECK(strstr(GetServerClient().mWindowID, "FakeClient (ConfigName)") != nullptr);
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

	// Connects again after losing the client
	DisconnectClient(client);
	SkipConnectDelay();
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));

	// After a disconnect by the server user, only checks if the client is still there
	Config::Client::SetProperty_ConnectAutoSuspended(GetClientConfig().mRuntimeID, true);
	GetServerClient().mbDisconnectPending = true;
	CHECK(ServerWaitUntil([&](){ client.Update(); return !client.IsConnected() && GetServerClient().mbIsFree; }));
	SkipConnectDelay();
	REQUIRE(client.Accept());
	CHECK(!client.Receive(client.mServerVersion));
	CHECK(GetClientConfig().mConnectAutoSuspended);

	// Once it is gone, the client can be connected to again
	client.CloseConnection();
	client.StopListening();
	CHECK(WaitUntil([](){ SkipConnectDelay(); return !GetClientConfig().mConnectAutoSuspended; }, 10000));
	REQUIRE(client.Listen());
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
	CHECK(IsWindowShown("Information")); // Instructions, only without any client
	ConnectClientAt(clients[0], 0);
	ServerRunFrames(10);
	CHECK(!IsWindowShown("Information"));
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
	ClickClientsMenu({"##TableClient", "Connected", 1, "FakeClient"});
	ServerRunFrames(5);
	CHECK(IsOnlyVisibleClient(1));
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
	CHECK(!FileRead("netImgui.cfg").empty());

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
	ClickClientsMenu({"##TableClient", "ConfigUnconnected", 0, " ... "});
	EditText(kWindowEdit, {"Display Name"}, "Canceled");
	ClickItem(kWindowEdit, {"Cancel"});
	CHECK(!IsWindowShown(kWindowEdit));
	CHECK(strcmp(GetClientConfig().mClientName, "NewConfig") == 0);

	// Connect
	ClickClientsMenu({"##TableClient", "ConfigUnconnected", 0, "Connect"});
	CHECK(client.AcceptAndHandshake());
	CHECK(ServerWaitUntil([](){ return GetServerClient().mbIsConnected && IsConfigStatus(Config::Client::eStatus::Connected); }));
	ServerRunFrames(10); // New window takes the focus, closing the menu

	// Disconnect
	ClickClientsMenu({"##TableClient", "ConfigConnected", 0, "Disconnect"});
	CHECK(IsWindowShown(kWindowConfirm));
	ClickItem(kWindowConfirm, {"Yes"});
	CHECK(ServerWaitUntil([&](){ client.Update(); return !client.IsConnected() && GetServerClient().mbIsFree; }));
	CHECK(GetClientConfig().mConnectAutoSuspended);
	client.StopListening();

	// Automatic connection
	REQUIRE(!GetClientConfig().mConnectAuto);
	ClickClientsMenu({"##TableClient", "ConfigUnconnected", 0, "##auto"});
	CHECK(GetClientConfig().mConnectAuto);
	ClickClientsMenu({"##TableClient", "ConfigUnconnected", 0, "##auto"});
	CHECK(!GetClientConfig().mConnectAuto);

	// Delete
	ClickClientsMenu({"##TableClient", "ConfigUnconnected", 0, " - "});
	CHECK(IsWindowShown(kWindowConfirm));
	ClickItem(kWindowConfirm, {"Cancel"});
	CHECK(Config::Client::GetConfigCount() == 1);
	ClickClientsMenu({"##TableClient", "ConfigUnconnected", 0, " - "});
	ClickItem(kWindowConfirm, {"Yes"});
	CHECK(Config::Client::GetConfigCount() == 0);
	CHECK(FileRead("netImgui.cfg").find("NewConfig") == std::string::npos);
	ServerShutdown();
}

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

// Something else than a NetImgui client connecting to the server
void Test_InvalidHandshake()
{
	const char request[] = "GET / HTTP/1.1\r\nHost: localhost\r\nUser-Agent: Something that is not a NetImgui client\r\nAccept: */*\r\n\r\n";
	FakeClient clientOther, client;
	FolderStartup();
	ServerStartup();
	REQUIRE(clientOther.ConnectSilent(Config::Server::sPort));
	REQUIRE(clientOther.SendData(request, sizeof(request)));
	CHECK(ServerWaitUntil([&](){ clientOther.Update(); return !clientOther.IsConnected(); }));
	CHECK(!GetServerClient().mbIsConnected);
	ConnectClient(client);
	ServerShutdown();
}

// Version command bigger than expected. The rest of it would be written past the end of the variable
void Test_InvalidHandshakeSize()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	REQUIRE(client.ConnectSilent(Config::Server::sPort));
	client.mVersion.mSize += 8;
	REQUIRE(client.SendData(&client.mVersion, sizeof(client.mVersion))); // Never send the additional data
	CHECK(ServerWaitUntil([&](){ client.Update(); return !client.IsConnected(); }, 2000));
	ServerShutdown();
}

// Invalid commands must be ignored, or end the connection.
// Checked before the server main loop is able to use the command, since the result would be unpredictable
template <typename TCondition>
void CheckCommandRefused(FakeClient& client, TCondition isReceived)
{
	client.SendName("Next command"); // Fails when connection already closed
	CHECK(WaitUntil([](){ return GetServerClient().mbIsReleased || !GetServerClient().mPendingClientNameIn.IsNull(); }, 2000));
	CHECK(!isReceived());
	ServerRunFrames(5);
	ServerShutdown();
}

void InvalidStartup(FakeClient& client)
{
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
}

// Command without any content
void Test_InvalidSizeSmall()
{
	FakeClient client;
	InvalidStartup(client);
	REQUIRE(client.SendHeader(Internal::CmdHeader::eCommands::Background, sizeof(Internal::CmdHeader)));
	CheckCommandRefused(client, [](){ return !GetServerClient().mPendingBackgroundIn.IsNull(); });
}

// Server would allocate this amount of memory, and wait for this much data
void Test_InvalidSizeBig()
{
	FakeClient client;
	InvalidStartup(client);
	REQUIRE(client.SendHeader(Internal::CmdHeader::eCommands::Background, 64*1024*1024));
	CheckCommandRefused(client, [](){ return !GetServerClient().mPendingBackgroundIn.IsNull(); });
}

// Texture without all of its pixels
void Test_InvalidTexture()
{
	FakeClient client;
	Internal::CmdTexture cmdTexture;
	InvalidStartup(client);
	cmdTexture.mTextureClientID	= 1001;
	cmdTexture.mFormat			= static_cast<uint8_t>(NetImgui::eTexFormat::kTexFmtRGBA8);
	cmdTexture.mWidth			= 64;
	cmdTexture.mHeight			= 64;
	cmdTexture.mpTextureData.SetOff(sizeof(cmdTexture.mpTextureData));
	REQUIRE(client.Send(cmdTexture));
	CheckCommandRefused(client, [](){ return GetServerClient().mPendingTextureReadIndex != GetServerClient().mPendingTextureWriteIndex; });
}

// Text located outside of the command
void Test_InvalidClipboard()
{
	FakeClient client;
	Internal::CmdClipboard cmdClipboard;
	InvalidStartup(client);
	cmdClipboard.mByteSize = 8;
	cmdClipboard.mContentUTF8.SetOff(1024*1024*1024);
	REQUIRE(client.Send(cmdClipboard));
	CheckCommandRefused(client, [](){ return !GetServerClient().mPendingClipboardIn.IsNull(); });
}

// Largest texture supported by most graphics APIs is accepted, but nothing bigger
void Test_TextureSizeLimit()
{
	Internal::CmdTexture cmdTexture; // Pixels are never accessed by the validation
	cmdTexture.mFormat		= static_cast<uint8_t>(NetImgui::eTexFormat::kTexFmtRGBA8);
	cmdTexture.mWidth		= 16384;
	cmdTexture.mHeight		= 16384;
	cmdTexture.mSize		= static_cast<uint32_t>(sizeof(cmdTexture)) + 16384u*16384u*4u;
	cmdTexture.mpTextureData.SetOff(sizeof(cmdTexture.mpTextureData));
	CHECK(Internal::IsCmdSizeValid(cmdTexture) && cmdTexture.ToPointersChecked());

	cmdTexture.mHeight		+= 1;
	cmdTexture.mSize		+= 16384u*4u;
	CHECK(!Internal::IsCmdSizeValid(cmdTexture));

	// Small enough in this format, but converted to RGBA by the server
	cmdTexture.mFormat		= static_cast<uint8_t>(NetImgui::eTexFormat::kTexFmtA8);
	cmdTexture.mSize		= static_cast<uint32_t>(sizeof(cmdTexture)) + 16384u*16385u;
	cmdTexture.mpTextureData.SetOff(sizeof(cmdTexture.mpTextureData)); // Was converted by the previous check
	CHECK(!cmdTexture.ToPointersChecked());
}

// Send a valid frame, followed by a corrupted one that must end the connection
void InvalidFrame(void (*pFrameModify)(Internal::CmdDrawFrame&), bool bCompressed)
{
	FakeClient client;
	InvalidStartup(client);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() == kColorA; }));
	client.mpFrameModify = pFrameModify;
	REQUIRE(client.SendFrame(kColorB, 0, bCompressed));
	CheckCommandRefused(client, [](){ return !GetServerClient().mbIsReleased || !GetServerClient().mPendingImguiDrawDataIn.IsNull(); });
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

// Frame with more vertices and indices than it claims
void Test_InvalidFrame()
{
	InvalidFrame([](Internal::CmdDrawFrame& frame){ frame.mTotalVerticeCount = frame.mTotalIndiceCount = 0; }, false);
}

// Draw using more indices than there is in the frame
void Test_InvalidFrameDraw()
{
	InvalidFrame([](Internal::CmdDrawFrame& frame){ GetOffsetData<Internal::ImguiDraw>(GetFirstGroup(frame).mpDraws)->mIdxCount = 1000; }, false);
}

// Data still inside of the command, but not aligned. Bound checks of the decompression rely on it
void Test_InvalidFrameAlign()
{
	InvalidFrame([](Internal::CmdDrawFrame& frame){ GetFirstGroup(frame).mpVertices.SetOff(GetFirstGroup(frame).mpVertices.GetOff() + 2); }, false);
}

// Compressed block copying more data than there is in the command
void Test_InvalidFrameDelta()
{
	InvalidFrame([](Internal::CmdDrawFrame& frame){ GetOffsetData<uint32_t>(GetFirstGroup(frame).mpIndices)[1] = 0xFFFFFFFF; }, true);
}

// Compressed block skipping past the end of the uncompressed data
void Test_InvalidFrameDeltaSkip()
{
	InvalidFrame([](Internal::CmdDrawFrame& frame){ GetOffsetData<uint32_t>(GetFirstGroup(frame).mpIndices)[0] = 0xFFFFFFFF; }, true);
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
	REQUIRE(EndToEndWaitUntil([](){ DrawWindow("Connect"); }, [](){ return GetServerClient().mbIsConnected && NetImgui::IsConnected(); }));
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
	int clickCount(0);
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

	REQUIRE(EndToEndWaitUntil(drawContent, [&](){ return textPos.y > 0.f && GetServerClient().mpImguiDrawData; }));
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

void Test_EndToEndClipboard()
{
	EndToEndStartup();
	EndToEndConnect();
	std::string clientText;
	auto drawContent = [&](){ const char* text = ImGui::GetClipboardText(); clientText = text ? text : ""; };

	gClipboard			= "From server \xC3\xA9";
	gbClipboardUpdated	= true;
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return clientText == "From server \xC3\xA9"; }));

	bool bCopied(false);
	CHECK(EndToEndWaitUntil([&](){ if( !bCopied ){ ImGui::SetClipboardText("From client \xC3\xA9"); bCopied = true; } }, [](){ return gClipboard == "From client \xC3\xA9"; }));
	CHECK(EndToEndWaitUntil(drawContent, [&](){ return clientText == "From client \xC3\xA9"; }));
	EndToEndShutdown();
}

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

//=================================================================================================
// TESTS : Specific bugs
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

// Colors of a new client must not be converted because of the previous client
void Test_SlotReuseColor()
{
	FakeClient clientBGRA, client;
	FolderStartup();
	ServerStartup();
	ConnectClientBGRA(clientBGRA);
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() != 0; }));
	DisconnectClient(clientBGRA);

	ConnectClient(client);
	REQUIRE(client.SendFrame(kColorA));
	REQUIRE(ServerWaitUntil([](){ return GetFrameColor() != 0; }));
	CHECK(GetFrameColor() == kColorA);
	ServerShutdown();
}

// Inputs and frame of the previous client must not go to the new one
void Test_SlotReuseState()
{
	FakeClient clientPrev, client;
	FolderStartup();
	ServerStartup();
	ConnectClient(clientPrev);
	ServerFrame();
	clientPrev.CloseConnection();
	REQUIRE(WaitUntil([](){ return GetServerClient().mbIsReleased; }));
	ServerClient& serverClient			= GetServerClient();
	serverClient.mMouseWheelPos[0]		= 5.f;
	serverClient.mMouseWheelPos[1]		= 6.f;
	serverClient.mPendingInputChars		= {'a', 'b'};
	serverClient.mpPendingDrawData		= Internal::netImguiNew<NetImguiServer::RemoteClient::NetImguiImDrawData>();
	REQUIRE(ServerWaitUntil([&](){ return serverClient.mbIsFree.load(); }));

	ConnectClient(client);
	CHECK(serverClient.mMouseWheelPos[0] == 0.f && serverClient.mMouseWheelPos[1] == 0.f);
	CHECK(serverClient.mPendingInputChars.empty());
	CHECK(serverClient.mpPendingDrawData == nullptr);
	ServerShutdown();
}

// Renaming a client must keep the same window, or it gets undocked
void Test_RenameKeepsWindow()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	ConnectClient(client);
	ServerFrame();
	const ImGuiID windowID = ImHashStr(GetServerClient().mWindowID);
	REQUIRE(client.SendName("Renamed"));
	REQUIRE(ServerWaitUntil([](){ return strcmp(GetServerClient().mInfoName, "Renamed") == 0; }));
	CHECK(ImHashStr(GetServerClient().mWindowID) == windowID);
	ServerShutdown();
}

// Longest names must not cut off the window index, or a rename gets a new window
void Test_RenameLongNames()
{
	FakeClient client;
	FolderStartup();
	ServerStartup();
	REQUIRE(client.Listen());
	AddClientConfig(client.mPort, false);
	Config::Client config				= GetClientConfig();
	const std::string configName		= std::string(sizeof(config.mClientName)-1, 'c');
	const std::string clientName		= std::string(sizeof(Internal::CmdClientName::mClientName)-1, 'n');
	Internal::StringCopy(config.mClientName, configName.c_str());
	Config::Client::SetConfig(config);
	Config::Client::SetProperty_ConnectRequest(GetClientConfig().mRuntimeID, true, false);
	REQUIRE(client.AcceptAndHandshake());
	REQUIRE(ServerWaitUntil([](){ return GetServerClient().mbIsConnected; }));
	const ImGuiID windowID				= ImHashStr(GetServerClient().mWindowID);
	REQUIRE(client.SendName(clientName.c_str()));
	REQUIRE(ServerWaitUntil([&](){ return clientName == GetServerClient().mInfoName; }));
	CHECK(ImHashStr(GetServerClient().mWindowID) == windowID);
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

// Text too long for 1 input command must be sent intact by the next ones
void Test_InputLongText()
{
	FolderStartup();
	ServerStartup();
	std::vector<uint16_t> textSent, textReceived;
	ServerClient& serverClient = GetServerClient();
	for(uint16_t i(0); i<600; ++i){
		textSent.push_back(static_cast<uint16_t>(i+1));
		serverClient.mPendingInputChars.push_back(static_cast<ImWchar>(i+1));
	}

	for(int i(0); i<4; ++i)
	{
		ImGui::NewFrame();
		ImGui::Begin("Input");
		serverClient.mLastUpdateTime = {}; // Force creating a new input command
		serverClient.CaptureImguiInput();
		ImGui::End();
		ImGui::Render();
		App::HAL_RenderDrawData(ImGui::GetDrawData());

		Internal::CmdInput* pInput = serverClient.TakePendingInput();
		REQUIRE(pInput);
		textReceived.insert(textReceived.end(), pInput->mKeyChars, pInput->mKeyChars + pInput->mKeyCharCount);
		Internal::netImguiDelete(pInput);
	}
	CHECK(textReceived == textSent);
	ServerShutdown();
}

// Server settings must go to the second file when the first one is read only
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

// Background picture without alpha channel
void Test_BackgroundNoAlpha()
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
	{"Connect",						Test_Connect,						"",													kExit_Success},
	{"Reconnect",					Test_Reconnect,						"",													kExit_Success},
	{"WrongVersion",				Test_WrongVersion,					"",													kExit_Success},
	{"Frame",						Test_Frame,							"",													kExit_Success},
	{"Compression",					Test_Compression,					"",													kExit_Success},
	{"Texture",						Test_Texture,						"",													kExit_Success},
	{"ColorFormat",					Test_ColorFormat,					"",													kExit_Success},
	{"ConfigClients",				Test_ConfigClients,					"",													kExit_Success},
	{"InputMouse",					Test_InputMouse,					"",													kExit_Success},
	{"InputKeys",					Test_InputKeys,						"",													kExit_Success},
	{"InputText",					Test_InputText,						"",													kExit_Success},
	{"Clipboard",					Test_Clipboard,						"",													kExit_Success},
	{"Background",					Test_Background,					"",													kExit_Success},
	{"BackgroundNewTexture",		Test_BackgroundNewTexture,			"",													kExit_Success},
	{"SlotReuseClipboard",			Test_SlotReuseClipboard,			"Clipboard not sent when reusing a client entry",	kExit_Success},
	{"ConnectOut",					Test_ConnectOut,					"",													kExit_Success},
	{"ConnectOutAuto",				Test_ConnectOutAuto,				"",													kExit_Success},
	{"ConnectOutRefused",			Test_ConnectOutRefused,				"",													kExit_Success},
	{"MultipleClients",				Test_MultipleClients,				"",													kExit_Success},
	{"MultipleClientsInput",		Test_MultipleClientsInput,			"",													kExit_Success},
	{"ServerFull",					Test_ServerFull,					"",													kExit_Success},
	{"ConnectSelection",			Test_ConnectSelection,				"",													kExit_Success},
	{"WindowClose",					Test_WindowClose,					"",													kExit_Success},
	{"WindowPlacement",				Test_WindowPlacement,				"",													kExit_Success},
	{"MenuSettings",				Test_MenuSettings,					"",													kExit_Success},
	{"MenuClients",					Test_MenuClients,					"",													kExit_Success},
	{"InvalidCommand",				Test_InvalidCommand,				"",													kExit_Success},
	{"InvalidHandshake",			Test_InvalidHandshake,				"",													kExit_Success},
	{"InvalidHandshakeSize",		Test_InvalidHandshakeSize,			"Handshake written past the end of the variable",	kExit_Success},
	{"InvalidSizeSmall",			Test_InvalidSizeSmall,				"Command without content accepted",					kExit_Success},
	{"InvalidSizeBig",				Test_InvalidSizeBig,				"Command size has no limit",						kExit_Success},
	{"InvalidTexture",				Test_InvalidTexture,				"Texture with missing pixels accepted",				kExit_Success},
	{"InvalidClipboard",			Test_InvalidClipboard,				"Text outside of the command accepted",				kExit_Success},
	{"InvalidFrame",				Test_InvalidFrame,					"Frame bigger than it claims accepted",				kExit_Success},
	{"InvalidFrameDraw",			Test_InvalidFrameDraw,				"Draw outside of its buffers accepted",				kExit_Success},
	{"InvalidFrameAlign",			Test_InvalidFrameAlign,				"Unaligned frame data accepted",					kExit_Success},
	{"InvalidFrameDelta",			Test_InvalidFrameDelta,				"Compressed data read out of bounds",				kExit_Success},
	{"InvalidFrameDeltaSkip",		Test_InvalidFrameDeltaSkip,			"Compressed data written out of bounds",			kExit_Success},
	{"TextureSizeLimit",			Test_TextureSizeLimit,				"",													kExit_Success},
	{"EndToEndDisplay",				Test_EndToEndDisplay,				"",													kExit_Success},
	{"EndToEndInput",				Test_EndToEndInput,					"",													kExit_Success},
	{"EndToEndClipboard",			Test_EndToEndClipboard,				"",													kExit_Success},
	{"BackgroundReplacedTexture",	Test_BackgroundReplacedTexture,		"Background keeps the replaced texture",			kExit_Success},
	{"EndToEndBackground",			Test_EndToEndBackground,			"",													kExit_Success},
	{"EndToEndConnectOut",			Test_EndToEndConnectOut,			"",													kExit_Success},
	{"SilentConnection",			Test_SilentConnection,				"Silent connection blocks the other ones",			kExit_Success},
	{"SilentConnectionShutdown",	Test_SilentConnectionShutdown,		"Silent connection blocks the shutdown",			kExit_Success},
	{"SlotReuseColor",				Test_SlotReuseColor,				"Color conversion kept from previous client",		kExit_Success},
	{"SlotReuseState",				Test_SlotReuseState,				"Inputs and frame kept from previous client",		kExit_Success},
	{"RenameKeepsWindow",			Test_RenameKeepsWindow,				"Renamed client gets a new window",					kExit_Success},
	{"RenameLongNames",				Test_RenameLongNames,				"Long names cut off the window index",				kExit_Success},
	{"PortChange",					Test_PortChange,					"Previous port still open after changing it",		kExit_Success},
	{"InputLongText",				Test_InputLongText,					"Long text not sent intact",						kExit_Success},
	{"ConfigReadOnly",				Test_ConfigReadOnly,				"Server settings missing from second file",			kExit_Success},
	{"BackgroundNoAlpha",			Test_BackgroundNoAlpha,				"",													kExit_Success},
};

} // namespace NetImguiTest

int main(int argc, char** argv)
{
	return NetImguiTest::UnitTestMain(argc, argv, NetImguiTest::kTests);
}
