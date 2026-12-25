//=================================================================================================
// CLIENT UNIT TEST
//-------------------------------------------------------------------------------------------------
// Runs the real NetImgui client code against a small fake server, over loopback.
// See 'Common\UnitTest.h' for how to run the tests and add new ones.
//=================================================================================================

#undef NDEBUG	// Dear ImGui and NetImgui asserts are part of what is tested, even in Release

#include "../Common/LoopbackOnly.h"

// Compiling the client inside this file gives access to its internal state
#define NETIMGUI_IMPLEMENTATION
#include <NetImgui_Api.h>
#include "../Common/ClientProgram.h"
#include "FakeServer.h"

namespace NetImguiTest
{

// Draw 1 frame and wait for the server to receive it
template <typename TDraw>
void ExchangeFrame(FakeServer& server, TDraw drawContent)
{
	const uint32_t frameCount = server.mFrameCount;
	DrawFrame(drawContent);
	REQUIRE(WaitUntil([&](){ server.Update(); return server.mFrameCount > frameCount; }));
}

void ExchangeFrame(FakeServer& server, const char* text)
{
	ExchangeFrame(server, [text](){ DrawWindow(text); });
}

//=================================================================================================
// Connection between the client and fake server
//=================================================================================================
bool ClientConnect(const FakeServer& server, NetImgui::ThreadFunctPtr threadFunction = nullptr)
{
	return NetImgui::ConnectToApp("TestClient", "127.0.0.1", server.mPort, threadFunction);
}

Internal::CmdInput CreateInput()
{
	Internal::CmdInput input;
	input.mScreenSize[0]	= 800;
	input.mScreenSize[1]	= 600;
	input.mMousePos[0]		= -1000; // Keep mouse away from windows, to not affect their look
	input.mMousePos[1]		= -1000;
	input.mDesiredFps		= 1000.f;
	return input;
}

void SendInput(FakeServer& server, Internal::CmdInput& input)
{
	REQUIRE(server.Send(input));
	REQUIRE(WaitUntil([](){ return !NetImgui::gpClientInfo->mPendingInputIn.IsNull(); }));
}

void SendInput(FakeServer& server, float desiredFps = 1000.f, float fontScale = 1.f)
{
	Internal::CmdInput input	= CreateInput();
	input.mDesiredFps			= desiredFps;
	input.mFontDPIScaling		= fontScale;
	SendInput(server, input);
}

// Note: Value returned by 'ConnectToApp' is ignored, it has its own test
void Connect(FakeServer& server, float desiredFps = 1000.f, float fontScale = 1.f)
{
	ClientConnect(server);
	REQUIRE(server.AcceptAndHandshake());
	REQUIRE(WaitUntil([](){ return NetImgui::IsConnected(); }));
	SendInput(server, desiredFps, fontScale);
}

//=================================================================================================
// Texture commands that the client is keeping in memory
//=================================================================================================
int GetTrackedTextureCount()
{
	return NetImgui::gpClientInfo->mTextureCmdTracked.Size;
}

void SendTexture(uint64_t textureID, uint8_t value)
{
	uint8_t pixels[8*8*4];
	memset(pixels, value, sizeof(pixels));
	NetImgui::SendDataTexture(static_cast<ImTextureID>(textureID), pixels, 8, 8, NetImgui::eTexFormat::kTexFmtRGBA8);
}

void DestroyTexture(uint64_t textureID)
{
	NetImgui::SendDataTexture(static_cast<ImTextureID>(textureID), nullptr, 0, 0, NetImgui::eTexFormat::kTexFmt_Invalid);
}

//=================================================================================================
// TESTS : General behavior
//=================================================================================================
void Test_Connect()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	CHECK(strcmp(server.mClientVersion.mClientName, "TestClient") == 0);
	CHECK(server.mClientVersion.mVersion == Internal::CmdVersion::eVersion::_current);
	CHECK(strcmp(NetImgui::GetServerName(), "FakeServer") == 0);

	NetImgui::SetClientName("Renamed");
	CHECK(WaitUntil([&](){ server.Update(); return server.mClientRename == "Renamed"; }));

	NetImgui::Disconnect();
	CHECK(!NetImgui::IsConnected());

	// Ask the server to select our window
	CHECK(server.mClientVersion.mFlags == 0);
	NetImgui::SetFocusOnConnect(true);
	Connect(server);
	CHECK(server.mClientVersion.mFlags == static_cast<uint8_t>(Internal::CmdVersion::eFlags::FocusOnConnect));
	ClientShutdown();
}

void Test_Reconnect()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());

	// Server hanging up before the handshake
	ClientConnect(server);
	REQUIRE(server.Accept());
	server.CloseClient();
	CHECK(WaitUntil([](){ return !NetImgui::IsConnectionPending(); }));
	CHECK(!NetImgui::IsConnected());

	// Disconnect by client
	Connect(server);
	ExchangeFrame(server, "First");
	NetImgui::Disconnect();
	CHECK(!NetImgui::IsConnected());
	DrawFrame([](){ DrawWindow("Local"); });

	// Disconnect by server
	Connect(server);
	ExchangeFrame(server, "Second");
	server.CloseClient();
	CHECK(WaitUntil([](){ return !NetImgui::IsConnected(); }));
	DrawFrame([](){ DrawWindow("Local"); });

	Connect(server);
	ExchangeFrame(server, "Third");
	ClientShutdown();
}

void Test_Frame()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	for(int i(0); i<3; ++i){
		ExchangeFrame(server, "A");
	}
	CHECK(server.mpFrame->mTotalVerticeCount > 0);
	CHECK(server.mpFrame->mTotalIndiceCount > 0);
	CHECK(server.mpFrame->mTotalDrawCount > 0);
	CHECK(server.mpFrame->mDisplayArea[2] == 800.f);
	CHECK(server.mpFrame->mDisplayArea[3] == 600.f);
	const std::vector<uint8_t> contentA = server.GetFrameContent();
	ExchangeFrame(server, "B");
	CHECK(server.GetFrameContent() != contentA);
	ExchangeFrame(server, "A");
	CHECK(server.GetFrameContent() == contentA);
	ClientShutdown();
}

void Test_Texture()
{
	constexpr uint64_t kTexBefore(1001), kTexAfter(1002);
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());

	SendTexture(kTexBefore, 0x11);
	Connect(server);
	ExchangeFrame(server, "Textures");
	SendTexture(kTexAfter, 0x22);

	auto isReceived = [&server](uint64_t textureID, uint8_t value)
	{
		server.Update();
		const FakeServer::Texture* pTexture = server.FindTexture(textureID);
		return	pTexture && pTexture->mStatus == Internal::CmdTexture::eType::Create &&
				pTexture->mWidth == 8 && pTexture->mHeight == 8 &&
				pTexture->mPixels == std::vector<uint8_t>(8*8*4, value);
	};
	CHECK(WaitUntil([&](){ return isReceived(kTexBefore, 0x11); }));
	CHECK(WaitUntil([&](){ return isReceived(kTexAfter, 0x22); }));

	SendTexture(kTexAfter, 0x33);
	CHECK(WaitUntil([&](){ return isReceived(kTexAfter, 0x33); }));

	DestroyTexture(kTexAfter);
	CHECK(WaitUntil([&](){ server.Update(); return server.FindTexture(kTexAfter)->mStatus == Internal::CmdTexture::eType::Destroy; }));
	ClientShutdown();
}

//=================================================================================================
// TESTS : Inputs
//=================================================================================================
void InputStartup(FakeServer& server)
{
	ClientStartup();
	ImGui::GetIO().ConfigInputTrickleEventQueue = false; // Apply every inputs received on the next frame
	REQUIRE(server.Listen());
	Connect(server);
	ExchangeFrame(server, "Input");
}

void SetKeyDown(Internal::CmdInput& input, int key)
{
	input.mInputDownMask[key/64] |= 1ull << (key%64);
}

void Test_InputMouse()
{
	FakeServer server;
	InputStartup(server);
	Internal::CmdInput input	= CreateInput();
	const ImGuiIO& io			= ImGui::GetIO();
	for(int button(0); button<Internal::CmdInput::ImGuiMouseButton_COUNT; ++button)
	{
		input.mMousePos[0]		= static_cast<int16_t>(100 + button);
		input.mMousePos[1]		= static_cast<int16_t>(200 + button*2);
		input.mMouseDownMask	= 1ull << button;
		SendInput(server, input);
		DrawFrame([&]()
		{
			CHECK(io.MousePos.x == input.mMousePos[0]);
			CHECK(io.MousePos.y == input.mMousePos[1]);
			for(int i(0); i<Internal::CmdInput::ImGuiMouseButton_COUNT; ++i){
				CHECK(ImGui::IsMouseDown(i) == (i == button));
			}
		});
	}
	input.mMouseDownMask = 0;
	SendInput(server, input);
	DrawFrame([](){ CHECK(!ImGui::IsAnyMouseDown()); });

	// Server sends the wheel total since connected, client must only apply the change
	input.mMouseWheelVert	= 2.f;
	input.mMouseWheelHoriz	= -1.f;
	SendInput(server, input);
	DrawFrame([&](){ CHECK(io.MouseWheel == 2.f && io.MouseWheelH == -1.f); });
	DrawFrame([&](){ CHECK(io.MouseWheel == 0.f && io.MouseWheelH == 0.f); });
	input.mMouseWheelVert	= 5.f;
	SendInput(server, input);
	DrawFrame([&](){ CHECK(io.MouseWheel == 3.f && io.MouseWheelH == 0.f); });
	ClientShutdown();
}

// Wheel totals restart with each connection, they must not be compared to the previous ones
void Test_InputReconnect()
{
	FakeServer server;
	InputStartup(server);
	const ImGuiIO& io			= ImGui::GetIO();
	Internal::CmdInput input	= CreateInput();
	input.mMouseWheelVert		= 10.f;
	input.mMouseWheelHoriz		= -10.f;
	SetKeyDown(input, Internal::CmdInput::ImGuiKey_A);
	SendInput(server, input);
	DrawFrame([](){});

	NetImgui::Disconnect();
	DrawFrame([](){});
	ClientConnect(server);
	REQUIRE(server.AcceptAndHandshake());
	REQUIRE(WaitUntil([](){ return NetImgui::IsConnected(); }));

	// No input received from the new connection yet, the previous one must not be applied again
	DrawFrame([&](){ CHECK(io.MouseWheel == 0.f && io.MouseWheelH == 0.f); });

	input						= CreateInput();
	input.mMouseWheelVert		= 1.f;
	SendInput(server, input);
	DrawFrame([&]()
	{
		CHECK(io.MouseWheel == 1.f && io.MouseWheelH == 0.f);
		CHECK(!ImGui::IsKeyDown(ImGuiKey_A)); // Key held when disconnecting is released
	});
	ClientShutdown();
}

// Each key has a unique combination of being up/down over the 8 passes, detecting any key mixup
void Test_InputKeys()
{
	FakeServer server;
	InputStartup(server);
	ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad; // Dear ImGui ignores gamepad keys without this
	for(int pass(0); pass<=8; ++pass)
	{
		Internal::CmdInput input	= CreateInput();
		auto isDown					= [pass](int key){ return pass < 8 && ((key+1) & (1 << pass)) != 0; };
		for(int key(0); key<Internal::CmdInput::ImGuiKey_MouseLeft; ++key){
			if( isDown(key) ){
				SetKeyDown(input, key);
			}
		}
		SendInput(server, input);
		DrawFrame([&]()
		{
			for(int key(0); key<Internal::CmdInput::ImGuiKey_MouseLeft; ++key)
			{
				const ImGuiKey imguiKey = static_cast<ImGuiKey>(ImGuiKey_NamedKey_BEGIN + key);
				if( imguiKey != ImGuiKey_Oem102 && ImGui::IsKeyDown(imguiKey) != isDown(key) ){ // Oem102 has its own test
					printf("         Problem with key '%s'\n", ImGui::GetKeyName(imguiKey));
					CHECK(ImGui::IsKeyDown(imguiKey) == isDown(key));
				}
			}
		});
	}

	// Modifiers
	const int mods[] = {Internal::CmdInput::ImGuiKey_ReservedForModCtrl,	Internal::CmdInput::ImGuiKey_ReservedForModShift,
						Internal::CmdInput::ImGuiKey_ReservedForModAlt,		Internal::CmdInput::ImGuiKey_ReservedForModSuper};
	for(int mod : mods)
	{
		Internal::CmdInput input = CreateInput();
		SetKeyDown(input, mod);
		SendInput(server, input);
		DrawFrame([&]()
		{
			CHECK(ImGui::GetIO().KeyCtrl	== (mod == mods[0]));
			CHECK(ImGui::GetIO().KeyShift	== (mod == mods[1]));
			CHECK(ImGui::GetIO().KeyAlt		== (mod == mods[2]));
			CHECK(ImGui::GetIO().KeySuper	== (mod == mods[3]));
		});
	}

	// Gamepad sticks
	Internal::CmdInput input = CreateInput();
	for(uint32_t i(0); i<Internal::CmdInput::kAnalog_Count; ++i){
		input.mInputAnalog[i] = 0.1f * static_cast<float>(i+1);
	}
	SendInput(server, input);
	DrawFrame([&]()
	{
		for(uint32_t i(0); i<Internal::CmdInput::kAnalog_Count; ++i){
			CHECK(ImGui::GetKeyData(static_cast<ImGuiKey>(ImGuiKey_GamepadLStickLeft + i))->AnalogValue == input.mInputAnalog[i]);
		}
	});
	ClientShutdown();
}

// Key found next to left 'Shift' on most non-US keyboards
void Test_InputKeyOem102()
{
	FakeServer server;
	InputStartup(server);
	Internal::CmdInput input = CreateInput();
	SetKeyDown(input, Internal::CmdInput::ImGuiKey_Oem102);
	SendInput(server, input);
	DrawFrame([](){ CHECK(ImGui::IsKeyDown(ImGuiKey_Oem102)); });
	ClientShutdown();
}

void Test_InputText()
{
	FakeServer server;
	InputStartup(server);
	const std::vector<uint16_t> text = {'H', 'e', 0x00E9, 0x3042, '!'};
	std::vector<uint16_t> received;

	// 2 inputs without a frame between them, nothing must be lost
	Internal::CmdInput input1	= CreateInput();
	Internal::CmdInput input2	= CreateInput();
	input1.mKeyCharCount		= 2;
	input2.mKeyCharCount		= 3;
	memcpy(input1.mKeyChars, &text[0], 2*sizeof(uint16_t));
	memcpy(input2.mKeyChars, &text[2], 3*sizeof(uint16_t));
	REQUIRE(server.Send(input1));
	REQUIRE(server.Send(input2));
	auto drawContent = [&received]()
	{
		for(ImWchar character : ImGui::GetIO().InputQueueCharacters){
			received.push_back(static_cast<uint16_t>(character));
		}
	};
	CHECK(WaitUntil([&](){ DrawFrame(drawContent); return received.size() >= text.size(); }));
	DrawFrame(drawContent);
	CHECK(received == text);
	ClientShutdown();
}

// Program can process some inputs itself, without Dear ImGui receiving them
void Test_InputCallbacks()
{
	static int sKeyCount(0), sCharCount(0), sModDownCount(0), sModUpCount(0);
	FakeServer server;
	InputStartup(server);
	NetImgui::SetKeyboardInputCallbacks(
		[](ImGuiKey key, bool bDown)
		{
			sKeyCount		+= key == ImGuiKey_A && bDown ? 1 : 0;
			sModDownCount	+= key == ImGuiMod_Ctrl && bDown ? 1 : 0;
			sModUpCount		+= key == ImGuiMod_Ctrl && !bDown ? 1 : 0;
			return key == ImGuiKey_A;
		},
		[](ImWchar character){ sCharCount += character == 'a' ? 1 : 0; return character == 'a'; });
	Internal::CmdInput input = CreateInput();
	SetKeyDown(input, Internal::CmdInput::ImGuiKey_A);
	SetKeyDown(input, Internal::CmdInput::ImGuiKey_B);
	input.mKeyChars[0]	= 'a';
	input.mKeyChars[1]	= 'b';
	input.mKeyCharCount	= 2;
	SendInput(server, input);
	DrawFrame([]()
	{
		CHECK(sKeyCount == 1 && sCharCount == 1);
		CHECK(!ImGui::IsKeyDown(ImGuiKey_A) && ImGui::IsKeyDown(ImGuiKey_B));
		CHECK(ImGui::GetIO().InputQueueCharacters.Size == 1 && ImGui::GetIO().InputQueueCharacters[0] == 'b');
	});

	// Modifiers are only reported when their state changes, not on every frame
	input				= CreateInput();
	SetKeyDown(input, Internal::CmdInput::ImGuiKey_ReservedForModCtrl);
	SendInput(server, input);
	DrawFrame([](){});
	DrawFrame([](){ CHECK(sModDownCount == 1 && sModUpCount == 0 && ImGui::GetIO().KeyCtrl); });
	input				= CreateInput();
	SendInput(server, input);
	DrawFrame([](){});
	DrawFrame([](){ CHECK(sModDownCount == 1 && sModUpCount == 1 && !ImGui::GetIO().KeyCtrl); });
	ClientShutdown();
}

//=================================================================================================
// TESTS : Clipboard
//=================================================================================================
void Test_Clipboard()
{
	static std::string sLocalClipboard = "Local";
	FakeServer server;
	ClientStartup();
	ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*)->const char* { return sLocalClipboard.c_str(); };
	ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text){ sLocalClipboard = text; };
	REQUIRE(server.Listen());
	Connect(server);
	ExchangeFrame(server, "Clipboard");

	const std::string texts[] = {"Text \xC3\xA9", std::string(200000, 'x'), ""};
	for(const std::string& text : texts)
	{
		// Server to client
		REQUIRE(server.SendClipboard(text.c_str()));
		CHECK(WaitUntil([&]()
		{
			ExchangeFrame(server, "Clipboard");
			const char* clipboard = ImGui::GetClipboardText();
			return clipboard && text == clipboard;
		}));

		// Client to server
		server.mClipboard = "None";
		DrawFrame([&](){ ImGui::SetClipboardText(text.c_str()); });
		CHECK(WaitUntil([&](){ server.Update(); return server.mClipboard == text; }));
	}

	// Local clipboard was left alone, and is back in use after disconnecting
	NetImgui::Disconnect();
	DrawFrame([](){ DrawWindow("Local"); });
	CHECK(strcmp(ImGui::GetClipboardText(), "Local") == 0);
	ImGui::SetClipboardText("Changed");
	CHECK(sLocalClipboard == "Changed");
	ClientShutdown();
}

//=================================================================================================
// TESTS : Background
//=================================================================================================
void Test_Background()
{
	constexpr uint64_t kTextureNone = Internal::CmdBackground::kDefaultTexture;
	const ImVec4 color1(0.1f, 0.2f, 0.3f, 0.4f), color2(0.5f, 0.6f, 0.7f, 0.8f), tint(0.9f, 0.8f, 0.7f, 0.6f), tintDefault(1.f, 1.f, 1.f, 0.5f);
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	auto isReceived = [&](const ImVec4& color, const ImVec4& textureTint, uint64_t textureID)
	{
		ExchangeFrame(server, "Background");
		return	memcmp(server.mBackground.mClearColor, &color, sizeof(color)) == 0 &&
				memcmp(server.mBackground.mTextureTint, &textureTint, sizeof(textureTint)) == 0 &&
				server.mBackground.mTextureId == textureID;
	};

	// Default settings are always sent once
	CHECK(WaitUntil([&](){ ExchangeFrame(server, "Background"); return server.mBackgroundCount == 1; }));
	NetImgui::SetBackground(color1);
	CHECK(WaitUntil([&](){ return isReceived(color1, tintDefault, kTextureNone); }));
	NetImgui::SetBackground(color2, tint);
	CHECK(WaitUntil([&](){ return isReceived(color2, tint, kTextureNone); }));
	NetImgui::SetBackground(color1, tint, static_cast<ImTextureID>(1001));
	CHECK(WaitUntil([&](){ return isReceived(color1, tint, 1001); }));

	// Nothing sent without a change
	const uint32_t count = server.mBackgroundCount;
	for(int i(0); i<5; ++i){
		ExchangeFrame(server, "Background");
	}
	CHECK(server.mBackgroundCount == count);

	// Sent again to a new server
	NetImgui::Disconnect();
	server.mBackground = Internal::CmdBackground();
	Connect(server);
	CHECK(WaitUntil([&](){ return isReceived(color1, tint, 1001); }));
	ClientShutdown();
}

//=================================================================================================
// TESTS : Server connecting to the client
//=================================================================================================
void ConnectToClient(FakeServer& server, uint32_t port)
{
	REQUIRE(server.Connect(port));
	REQUIRE(server.mClientVersion.mFlags == 0);
	REQUIRE(WaitUntil([](){ return NetImgui::IsConnected(); }));
	SendInput(server);
	ExchangeFrame(server, "Connected");
}

void Test_ConnectFromApp()
{
	FakeServer server;
	ClientStartup();
	const uint32_t port = GetFreePort();
	NetImgui::ConnectFromApp("TestClient", port);
	DrawFrame([](){ DrawWindow("Local"); });
	CHECK(!NetImgui::IsConnected());

	// Client keeps waiting for a new connection, after losing one
	for(int i(0); i<3; ++i)
	{
		ConnectToClient(server, port);
		CHECK(strcmp(server.mClientVersion.mClientName, "TestClient") == 0);
		server.CloseClient();
		CHECK(WaitUntil([](){ return !NetImgui::IsConnected(); }));
		DrawFrame([](){ DrawWindow("Local"); });
	}

	NetImgui::Disconnect();
	CHECK(!server.Connect(port));
	ClientShutdown();
}

void Test_ConnectFromAppTakeover()
{
	constexpr uint8_t kFlagForce		= static_cast<uint8_t>(Internal::CmdVersion::eFlags::ConnectForce);
	constexpr uint8_t kFlagExclusive	= static_cast<uint8_t>(Internal::CmdVersion::eFlags::ConnectExclusive);
	constexpr uint8_t kFlagConnected	= static_cast<uint8_t>(Internal::CmdVersion::eFlags::IsConnected);
	constexpr uint8_t kFlagUnavailable	= static_cast<uint8_t>(Internal::CmdVersion::eFlags::IsUnavailable);
	FakeServer server1, server2, server3;
	ClientStartup();
	const uint32_t port = GetFreePort();
	NetImgui::ConnectFromApp("TestClient", port);
	ConnectToClient(server1, port);

	// Refused by default, the first server stays connected
	REQUIRE(server2.Connect(port));
	CHECK(server2.mClientVersion.mFlags == kFlagConnected);
	CHECK(WaitUntil([&](){ server2.Update(); return !server2.IsConnected(); }));
	ExchangeFrame(server1, "First");

	// Forced, and refusing others from now on
	server2.mVersion.mFlags = kFlagForce | kFlagExclusive;
	REQUIRE(server2.Connect(port));
	CHECK(server2.mClientVersion.mFlags == 0);
	CHECK(WaitUntil([&](){ server1.Update(); return !server1.IsConnected(); }));
	REQUIRE(WaitUntil([](){ return NetImgui::IsConnected(); }));
	SendInput(server2);
	ExchangeFrame(server2, "Second");

	server3.mVersion.mFlags = kFlagForce;
	REQUIRE(server3.Connect(port));
	CHECK(server3.mClientVersion.mFlags == (kFlagConnected | kFlagUnavailable));
	CHECK(WaitUntil([&](){ server3.Update(); return !server3.IsConnected(); }));
	ExchangeFrame(server2, "Second");
	ClientShutdown();
}

// Connection replaced between 2 frames, without the program ever drawing while disconnected.
// The new server knows nothing of the textures sent to the previous one, and must receive them all
void ConnectionReplaced(bool bForced)
{
	constexpr uint64_t kTexUser(1001);
	FakeServer server1, server2;
	ClientStartup();
	const uint32_t port = GetFreePort();
	NetImgui::ConnectFromApp("TestClient", port);
	ConnectToClient(server1, port);
	SendTexture(kTexUser, 0x11);
	REQUIRE(WaitUntil([&](){ ExchangeFrame(server1, "Textures"); return server1.FindTexture(kTexUser) != nullptr; }));
	const size_t managedCount = static_cast<size_t>(NetImgui::gpClientInfo->mTexturesManagedList.Size);
	REQUIRE(managedCount > 0 && server1.mTextures.size() > managedCount);

	if( bForced ){
		server2.mVersion.mFlags = static_cast<uint8_t>(Internal::CmdVersion::eFlags::ConnectForce);
	}
	else{
		server1.CloseClient();
		REQUIRE(WaitUntil([](){ return !NetImgui::IsConnected(); }));
	}
	ConnectToClient(server2, port);
	for(int i(0); i<5; ++i){
		ExchangeFrame(server2, "Textures");
	}
	const bool bUserReceived	= server2.FindTexture(kTexUser) != nullptr;
	const size_t otherReceived	= server2.mTextures.size() - (bUserReceived ? 1 : 0);
	printf("         User texture received: %i, Dear ImGui textures received: %i of %i\n", bUserReceived, static_cast<int>(otherReceived), static_cast<int>(managedCount));
	CHECK(bUserReceived);
	CHECK(otherReceived >= managedCount);
	ClientShutdown();
}
void Test_TextureTakeover()			{ ConnectionReplaced(true); }
void Test_TextureQuickReconnect()	{ ConnectionReplaced(false); }
//=================================================================================================
// TESTS : Invalid data
//=================================================================================================

// Valid commands that a client has no use for, and commands that it doesn't know
void Test_InvalidCommand()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	ExchangeFrame(server, "A");
	Internal::CmdBackground cmdBackground, cmdUnknown;
	cmdUnknown.mType = static_cast<Internal::CmdHeader::eCommands>(200);
	REQUIRE(server.Send(cmdBackground));
	REQUIRE(server.Send(server.mVersion));
	REQUIRE(server.Send(cmdUnknown));
	REQUIRE(server.SendHeader(Internal::CmdHeader::eCommands::Count, sizeof(Internal::CmdHeader)));
	SendInput(server);
	ExchangeFrame(server, "B");

	// Connection lost in the middle of a header, then in the middle of a command
	for(size_t size : {size_t(3), sizeof(Internal::CmdInput)/2})
	{
		Internal::CmdInput input = CreateInput();
		REQUIRE(server.SendData(&input, size));
		server.CloseClient();
		CHECK(WaitUntil([](){ return !NetImgui::IsConnected(); }));
		DrawFrame([](){ DrawWindow("Local"); });
		Connect(server);
		ExchangeFrame(server, "C");
	}
	ClientShutdown();
}

// Something else than a NetImgui server answering the client
void Test_InvalidHandshake()
{
	const char answer[] = "HTTP/1.1 400 Bad Request\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n<html><body>Something that is not a NetImgui server</body></html>";
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	ClientConnect(server);
	REQUIRE(server.Accept());
	REQUIRE(server.SendData(answer, sizeof(answer)));
	CHECK(WaitUntil([](){ return !NetImgui::IsConnectionPending(); }));
	CHECK(!NetImgui::IsConnected());
	Connect(server);
	ExchangeFrame(server, "Valid");
	ClientShutdown();
}

// Version command bigger than expected. The rest of it would be written past the end of the variable
void Test_InvalidHandshakeSize()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	ClientConnect(server);
	REQUIRE(server.Accept());
	server.mVersion.mSize += 8;
	REQUIRE(server.SendData(&server.mVersion, sizeof(server.mVersion))); // Never send the additional data
	CHECK(WaitUntil([](){ return !NetImgui::IsConnectionPending(); }, 2000));
	CHECK(!NetImgui::IsConnected());
	ClientShutdown();
}

// Invalid commands must be ignored, or end the connection.
// Checked before drawing a frame, since the result of using the command would be unpredictable
void InvalidSize(uint32_t claimedSize)
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	ExchangeFrame(server, "A");
	REQUIRE(NetImgui::gpClientInfo->mPendingInputIn.IsNull());
	REQUIRE(server.SendHeader(Internal::CmdHeader::eCommands::Clipboard, claimedSize));
	Internal::CmdInput input = CreateInput();
	server.Send(input); // Fails when connection already closed
	CHECK(WaitUntil([](){ return !NetImgui::IsConnected() || !NetImgui::gpClientInfo->mPendingInputIn.IsNull(); }, 2000));
	CHECK(NetImgui::gpClientInfo->mPendingClipboardIn.IsNull());
	DrawFrame([](){ DrawWindow("A"); });
	ClientShutdown();
}

// Command without any content
void Test_InvalidSizeSmall()	{ InvalidSize(sizeof(Internal::CmdHeader)); }

// Client would allocate this amount of memory (more than any reasonable clipboard), and wait for this much data
void Test_InvalidSizeBig()		{ InvalidSize(256*1024*1024); }

// More characters than there's room for in the command, reading past the end of the list
void Test_InvalidKeyCount()
{
	constexpr size_t kCharCount = sizeof(Internal::CmdInput::mKeyChars) / sizeof(uint16_t);
	FakeServer server;
	InputStartup(server);
	Internal::CmdInput input	= CreateInput();
	input.mKeyCharCount			= static_cast<uint16_t>(kCharCount + 20);
	for(uint16_t& character : input.mKeyChars){
		character = 'a';
	}
	REQUIRE(server.Send(input));
	REQUIRE(WaitUntil([](){ return !NetImgui::IsConnected() || !NetImgui::gpClientInfo->mPendingInputIn.IsNull(); }));
	DrawFrame([=]()
	{
		CHECK(ImGui::GetIO().InputQueueCharacters.Size <= static_cast<int>(kCharCount));
		for(ImWchar character : ImGui::GetIO().InputQueueCharacters){
			CHECK(character == 'a');
		}
	});
	ClientShutdown();
}

//=================================================================================================
// TESTS : Specific bugs
//=================================================================================================

// Compression off then on, with values changing then changing back
void Test_CompressionToggle()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);

	// Get every glyphs in the font atlas first, so drawing the same text always gives the same result
	NetImgui::SetCompressionMode(NetImgui::eCompressionMode::kForceDisable);
	for(int i(0); i<3; ++i){
		ExchangeFrame(server, "A");
		ExchangeFrame(server, "B");
	}
	const std::vector<uint8_t> contentB = server.GetFrameContent();
	ExchangeFrame(server, "A");
	const std::vector<uint8_t> contentA = server.GetFrameContent();
	REQUIRE(contentA != contentB);
	REQUIRE(server.mFrameCountPacked == 0);

	for(int i(0); i<3; ++i)
	{
		const uint32_t packedCount = server.mFrameCountPacked;
		NetImgui::SetCompressionMode(NetImgui::eCompressionMode::kForceEnable);
		for(int j(0); j<3; ++j){
			ExchangeFrame(server, "A");
			CHECK(server.GetFrameContent() == contentA);
		}
		CHECK(server.mFrameCountPacked > packedCount);

		NetImgui::SetCompressionMode(NetImgui::eCompressionMode::kForceDisable);
		ExchangeFrame(server, "B");
		CHECK(server.GetFrameContent() == contentB);
	}
	CHECK(server.mFrameCountInvalid == 0);
	ClientShutdown();
}

// Replaced textures must be released, connected or not
void Test_TextureReplaceLeak(bool bConnected)
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	if( bConnected ){
		Connect(server);
	}

	auto update = [&](int count)
	{
		for(int i(0); i<count; ++i)
		{
			SendTexture(1001, static_cast<uint8_t>(i));
			if( bConnected )	ExchangeFrame(server, "Textures");
			else				DrawFrame([](){ DrawWindow("Textures"); });
		}
	};
	update(10);
	const int trackedCount = GetTrackedTextureCount();
	update(100);
	// A few more frames, since commands are only released once done being sent
	CHECK(WaitUntil([&](){
		DrawFrame([](){ DrawWindow("Textures"); });
		server.Update();
		return GetTrackedTextureCount() <= trackedCount; }, 1000));
	ClientShutdown();
}
void Test_TextureReplaceConnected()		{ Test_TextureReplaceLeak(true); }
void Test_TextureReplaceDisconnected()	{ Test_TextureReplaceLeak(false); }

// Nothing should remain of a destroyed texture, connected or not
void Test_TextureDestroyLeak(bool bConnected)
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	if( bConnected ){
		Connect(server);
	}

	auto update = [&]()
	{
		DrawFrame([](){ DrawWindow("Textures"); });
		server.Update();
	};
	REQUIRE(WaitUntil([&](){ update(); return GetTrackedTextureCount() == 0; }));
	for(uint64_t i(0); i<20; ++i)
	{
		SendTexture(1001+i, 0x11);
		update();
		DestroyTexture(1001+i);
		update();
	}
	CHECK(WaitUntil([&](){ update(); return GetTrackedTextureCount() == 0; }, 1000));
	ClientShutdown();
}
void Test_TextureDestroyConnected()		{ Test_TextureDestroyLeak(true); }
void Test_TextureDestroyDisconnected()	{ Test_TextureDestroyLeak(false); }

// Connection lost with textures still waiting to be sent, then replaced or destroyed before connecting again
void Test_TexturePendingDisconnect()
{
	constexpr uint64_t kTexCount(8);
	constexpr uint16_t kTexSize(1024);
	const std::vector<uint8_t> pixels(kTexSize*kTexSize*4, 0x11);
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	for(int i(0); i<5; ++i)
	{
		// Server isn't reading, so these can't all be sent
		Connect(server);
		for(uint64_t j(0); j<kTexCount; ++j){
			NetImgui::SendDataTexture(static_cast<ImTextureID>(1001+j), const_cast<uint8_t*>(pixels.data()), kTexSize, kTexSize, NetImgui::eTexFormat::kTexFmtRGBA8);
		}
		REQUIRE(NetImgui::gpClientInfo->mTextureServerPending.load() != nullptr);
		NetImgui::Disconnect();
		CHECK(NetImgui::gpClientInfo->mTextureServerPending.load() == nullptr);

		// Replaced and destroyed without drawing any frame, old commands must be released right away
		SendTexture(1001, 0x22);
		for(uint64_t j(1); j<kTexCount; ++j){
			DestroyTexture(1001+j);
		}
		CHECK(GetTrackedTextureCount() == 1);

		// Only the remaining texture is sent to the next server
		server.mTextures.clear();
		Connect(server);
		ExchangeFrame(server, "Textures");
		REQUIRE(WaitUntil([&](){ server.Update(); return server.FindTexture(1001) != nullptr; }));
		CHECK(server.FindTexture(1001)->mPixels == std::vector<uint8_t>(8*8*4, 0x22));
		for(uint64_t j(1); j<kTexCount; ++j){
			CHECK(server.FindTexture(1001+j) == nullptr);
		}
		NetImgui::Disconnect();
		DestroyTexture(1001);
		CHECK(GetTrackedTextureCount() == 0);
	}
	ClientShutdown();
}

// Skipped frames must not replace the local settings with the server ones
void Test_FrameSkipSettings()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	DrawFrame([](){ DrawWindow("Local"); });
	const float localFontScale = ImGui::GetStyle().FontScaleDpi;

	// Server only wants 1 frame per 10 seconds, every frames after the first are skipped
	Connect(server, 0.1f, localFontScale*2.f);
	ExchangeFrame(server, "Remote");
	for(int i(0); i<5; ++i){
		REQUIRE(NetImgui::NewFrame(true) == false);
	}

	NetImgui::Disconnect();
	DrawFrame([](){ DrawWindow("Local"); });
	CHECK(ImGui::GetStyle().FontScaleDpi == localFontScale);
	CHECK(ImGui::GetIO().DisplaySize.x == kLocalDisplaySize.x);
	CHECK(ImGui::GetIO().DisplaySize.y == kLocalDisplaySize.y);
	ClientShutdown();
}

// 'ConnectToApp' must return true once a connection attempt has started
void Test_ConnectReturnValue()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	const bool bStarted = ClientConnect(server);
	REQUIRE(server.AcceptAndHandshake());
	REQUIRE(WaitUntil([](){ return NetImgui::IsConnected(); }));
	CHECK(bStarted);
	ClientShutdown();
}

// Shutdown must wait on the communication thread, even when it hasn't really started yet
static std::atomic_bool sbShutdownDone(false);
static std::atomic_bool sbThreadLate(false);
static std::atomic_bool sbThreadDone(false);
void DelayedThread(void threadFunction(void*), void* pClient)
{
	std::thread([threadFunction, pClient]()
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		// Client was already deleted, running the thread would use freed memory
		if( sbShutdownDone ){
			sbThreadLate = true;
		}
		else{
			threadFunction(pClient);
		}
		sbThreadDone = true;
	}).detach();
}

void Test_ConnectThenShutdown()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	ClientConnect(server, DelayedThread);
	NetImgui::Shutdown();
	sbShutdownDone = true;
	REQUIRE(WaitUntil([](){ return sbThreadDone.load(); }));
	CHECK(!sbThreadLate);
}

// Disconnecting must not wait on a server that never answers
void Test_DisconnectSilentServer()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	ClientConnect(server);
	REQUIRE(server.Accept());
	REQUIRE(WaitUntil([](){ return NetImgui::gpClientInfo->mbComInitActive.load(); }));

	const auto startTime = std::chrono::steady_clock::now();
	NetImgui::Disconnect();
	const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime).count();
	CHECK(elapsedMs < 1000);
	ClientShutdown();
}

// Draw list without any vertices or indices
void Test_CallbackOnlyDrawList()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	for(int i(0); i<3; ++i){
		ExchangeFrame(server, "A");
	}
	const std::vector<uint8_t> content	= server.GetFrameContent();
	const uint32_t groupCount			= server.mpFrame->mDrawGroupCount;
	ExchangeFrame(server, []()
	{
		DrawWindow("A");
		ImGui::GetForegroundDrawList()->AddCallback([](const ImDrawList*, const ImDrawCmd*){}, nullptr);
	});

	// The empty draw list must not have altered the other ones
	CHECK(server.mpFrame->mDrawGroupCount == groupCount+1);
	CHECK(server.GetFrameContent() == content);
	ClientShutdown();
}

//=================================================================================================
// LIST OF TESTS
//=================================================================================================
const Test kTests[] =
{
	{"Connect",						Test_Connect,						"",													kExit_Success},
	{"Reconnect",					Test_Reconnect,						"",													kExit_Success},
	{"Frame",						Test_Frame,							"",													kExit_Success},
	{"Texture",						Test_Texture,						"",													kExit_Success},
	{"InputMouse",					Test_InputMouse,					"",													kExit_Success},
	{"InputReconnect",				Test_InputReconnect,				"",													kExit_Success},
	{"InputKeys",					Test_InputKeys,						"",													kExit_Success},
	{"InputKeyOem102",				Test_InputKeyOem102,				"Oem102 key not received",							kExit_Check},
	{"InputText",					Test_InputText,						"",													kExit_Success},
	{"InputCallbacks",				Test_InputCallbacks,				"",													kExit_Success},
	{"Clipboard",					Test_Clipboard,						"",													kExit_Success},
	{"Background",					Test_Background,					"",													kExit_Success},
	{"ConnectFromApp",				Test_ConnectFromApp,				"",													kExit_Success},
	{"ConnectFromAppTakeover",		Test_ConnectFromAppTakeover,		"",													kExit_Success},
	{"TextureTakeover",				Test_TextureTakeover,				"Textures not sent again to a new server",			kExit_Success},
	{"TextureQuickReconnect",		Test_TextureQuickReconnect,			"Textures not sent again to a new server",			kExit_Success},
	{"InvalidCommand",				Test_InvalidCommand,				"",													kExit_Success},
	{"InvalidHandshake",			Test_InvalidHandshake,				"",													kExit_Success},
	{"InvalidHandshakeSize",			Test_InvalidHandshakeSize,			"Handshake written past the end of the variable",	kExit_Success},
	{"InvalidSizeSmall",			Test_InvalidSizeSmall,				"Command without content accepted",					kExit_Check},
	{"InvalidSizeBig",				Test_InvalidSizeBig,				"Command size has no limit",						kExit_Check},
	{"InvalidKeyCount",				Test_InvalidKeyCount,				"Characters read past the end of the list",			kExit_Check},
	{"CompressionToggle",			Test_CompressionToggle,				"Corrupted display after toggling compression",		kExit_Success},
	{"TextureReplaceConnected",		Test_TextureReplaceConnected,		"Replaced textures never released",					kExit_Success},
	{"TextureReplaceDisconnected",	Test_TextureReplaceDisconnected,	"Replaced textures never released",					kExit_Success},
	{"TextureDestroyConnected",		Test_TextureDestroyConnected,		"Destroyed textures never released",				kExit_Success},
	{"TextureDestroyDisconnected",	Test_TextureDestroyDisconnected,	"Destroyed textures never released",				kExit_Success},
	{"TexturePendingDisconnect",	Test_TexturePendingDisconnect,		"Unsent textures never released",					kExit_Success},
	{"FrameSkipSettings",			Test_FrameSkipSettings,				"Skipped frame overwrites local settings",			kExit_Success},
	{"ConnectReturnValue",			Test_ConnectReturnValue,			"Successful connection attempt returns false",		kExit_Success},
	{"ConnectThenShutdown",			Test_ConnectThenShutdown,			"Shutdown ignores a thread still starting",			kExit_Success},
	{"DisconnectSilentServer",		Test_DisconnectSilentServer,		"Disconnect waits on a silent server",				kExit_Success},
	{"CallbackOnlyDrawList",		Test_CallbackOnlyDrawList,			"Assert on a draw list without vertices",			kExit_Success},
};

} // namespace NetImguiTest

int main(int argc, char** argv)
{
	return NetImguiTest::UnitTestMain(argc, argv, NetImguiTest::kTests);
}
