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

void Connect(FakeServer& server, float desiredFps = 1000.f, float fontScale = 1.f)
{
	REQUIRE(ClientConnect(server)); // True once a connection attempt has started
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

	// Draw list without any vertices or indices, must not alter the other ones
	const uint32_t groupCount = server.mpFrame->mDrawGroupCount;
	ExchangeFrame(server, []()
	{
		DrawWindow("A");
		ImGui::GetForegroundDrawList()->AddCallback([](const ImDrawList*, const ImDrawCmd*){}, nullptr);
	});
	CHECK(server.mpFrame->mDrawGroupCount == groupCount+1);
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

// A program can use any value as texture ID, including the ones given to Dear ImGui textures
void Test_TextureIDCollision()
{
	constexpr uint64_t kTexUser(1); // Same value as the first Dear ImGui texture (font)
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	ExchangeFrame(server, "Textures");

	const Internal::ClientTextureID fontID = Internal::ConvertToClientTexID(ImGui::GetIO().Fonts->TexRef);
	SendTexture(kTexUser, 0x11);
	ExchangeFrame(server, "Textures");
	CHECK(fontID != kTexUser);
	CHECK(WaitUntil([&](){
		server.Update();
		const FakeServer::Texture* pUser = server.FindTexture(kTexUser);
		return pUser && pUser->mPixels == std::vector<uint8_t>(8*8*4, 0x11);
	}));
	CHECK(server.FindTexture(fontID) != nullptr);

	// Text must be drawn with the font texture
	bool bFontDrawn(false);
	for(uint32_t i(0); i<server.mpFrame->mDrawGroupCount; ++i){
		const Internal::ImguiDrawGroup& group = server.mpFrame->mpDrawGroups[i];
		for(uint32_t j(0); j<group.mDrawCount; ++j){
			bFontDrawn |= group.mpDraws[j].mClientTexId == fontID;
		}
	}
	CHECK(bFontDrawn);
	ClientShutdown();
}

// Files are only sent to a server that supports them, up to the size it accepts
void Test_File()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	Connect(server);
	CHECK(!NetImgui::SendFile("File.bin", "", "Content", 7));
	NetImgui::Disconnect();

	CHECK(!NetImgui::SendFile("Empty.bin", "", nullptr, 0));
	server.mVersion.mFileSizeMaxMB = 1;
	Connect(server);
	const bool bSent = NetImgui::SendFile("File.bin", "", "Content", 7);
	CHECK(bSent == (NETIMGUI_SENDFILE_ENABLED != 0));
	ExchangeFrame(server, "File");
	CHECK(server.mFileCount == (bSent ? 1u : 0u));

	// Exactly the maximum size of this server, then 1 more byte
	const std::vector<uint8_t> content(1024*1024 + 1, 0x11);
	CHECK(NetImgui::SendFile("Max.bin", "", content.data(), content.size() - 1) == bSent);
	CHECK(!NetImgui::SendFile("TooBig.bin", "", content.data(), content.size()));
	ExchangeFrame(server, "File");
	CHECK(server.mFileCount == (bSent ? 2u : 0u));
	NetImgui::Disconnect();

	// The next server has its own maximum
	server.mVersion.mFileSizeMaxMB = 2;
	Connect(server);
	CHECK(NetImgui::SendFile("Bigger.bin", "", content.data(), content.size()) == bSent);
	ExchangeFrame(server, "File");
	CHECK(server.mFileCount == (bSent ? 3u : 0u));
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

// A click or key can be pressed and released between 2 client frames
void Test_InputTap()
{
	FakeServer server;
	InputStartup(server);
	ImGui::GetIO().ConfigInputTrickleEventQueue = true; // Dear ImGui default, spreading a press and release over 2 frames
	Internal::CmdInput input	= CreateInput();
	input.mMouseDownMask		= 1;
	SetKeyDown(input, Internal::CmdInput::ImGuiKey_A);
	SendInput(server, input);
	input						= CreateInput();
	input.mMouseDownMask		= 2; // Only used to know when this input replaced the previous one
	REQUIRE(server.Send(input));
	REQUIRE(WaitUntil([](){ return (NetImgui::gpClientInfo->mPressedMouseMask & 2) != 0; }));

	int mousePressed(0), keyPressed(0);
	bool bMouseDown(false), bKeyDown(false);
	for(int frame(0); frame<8; ++frame)
	{
		DrawFrame([&]()
		{
			mousePressed	+= !bMouseDown && ImGui::IsMouseDown(0) ? 1 : 0;
			keyPressed		+= !bKeyDown && ImGui::IsKeyDown(ImGuiKey_A) ? 1 : 0;
			bMouseDown		= ImGui::IsMouseDown(0);
			bKeyDown		= ImGui::IsKeyDown(ImGuiKey_A);
		});
	}
	CHECK(mousePressed == 1 && !bMouseDown);
	CHECK(keyPressed == 1 && !bKeyDown);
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
				if( ImGui::IsKeyDown(imguiKey) != isDown(key) ){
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

// Client uses the next available port, when others are already listening on the ones it wants
void Test_ConnectFromAppPortTaken()
{
	FakeServer server, other1, other2;
	ClientStartup();
	REQUIRE(other1.Listen());
	other2.mPort = other1.mPort + 1;
	REQUIRE(other2.Listen());

	// Enough ports are tried by default
	CHECK(NetImgui::ConnectFromApp("TestClient", other1.mPort));
	ConnectToClient(server, other1.mPort + 2);
	server.CloseClient();

	// Value set by the application
	NetImgui::SetClientPortRetry(0);
	CHECK(!NetImgui::ConnectFromApp("TestClient", other1.mPort));
	NetImgui::SetClientPortRetry(1);
	CHECK(!NetImgui::ConnectFromApp("TestClient", other1.mPort));
	NetImgui::SetClientPortRetry(2);
	CHECK(NetImgui::ConnectFromApp("TestClient", other1.mPort));
	ConnectToClient(server, other1.mPort + 2);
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
// Same port reached with an IPv4 or IPv6 address, in both connection directions
void Test_ConnectIPv6()
{
	FakeServer server;
	ClientStartup();
	if( !IsIPv6Available() ){
		return;
	}

	// Client reaching the server
	REQUIRE(server.Listen());
	for(const char* host : {"::1", "127.0.0.1", "localhost"})
	{
		CHECK(NetImgui::ConnectToApp("TestClient", host, server.mPort));
		CHECK(server.AcceptAndHandshake());
		CHECK(WaitUntil([](){ return NetImgui::IsConnected(); }));
		SendInput(server);
		ExchangeFrame(server, host);
		NetImgui::Disconnect();
		CHECK(WaitUntil([](){ return !NetImgui::IsConnected(); }));
	}
	server.StopListening();
	CHECK(!NetImgui::ConnectToApp("TestClient", "::1", server.mPort));

	// Server reaching the client
	const uint32_t port = GetFreePort();
	NetImgui::ConnectFromApp("TestClient", port);
	for(const char* host : {"::1", "127.0.0.1", "::1"})
	{
		CHECK(server.Connect(port, host));
		CHECK(WaitUntil([](){ return NetImgui::IsConnected(); }));
		SendInput(server);
		ExchangeFrame(server, host);
		server.CloseClient();
		CHECK(WaitUntil([](){ return !NetImgui::IsConnected(); }));
	}
	NetImgui::Disconnect();
	CHECK(!server.Connect(port, "::1"));
	ClientShutdown();
}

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

// Something else than a NetImgui server answering the client, or a server with an invalid version command
void Test_InvalidHandshake()
{
	const char answer[] = "HTTP/1.1 400 Bad Request\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n<html><body>Something that is not a NetImgui server</body></html>";
	Internal::CmdVersion versionTooBig;
	versionTooBig.mSize += 8; // Additional data is never sent
	const std::pair<const void*, size_t> answers[] = {{answer, sizeof(answer)}, {&versionTooBig, sizeof(versionTooBig)}};
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	for(const auto& data : answers)
	{
		ClientConnect(server);
		REQUIRE(server.Accept());
		REQUIRE(server.SendData(data.first, data.second));
		CHECK(WaitUntil([](){ return !NetImgui::IsConnectionPending(); }, 2000));
		CHECK(!NetImgui::IsConnected());
	}
	Connect(server);
	ExchangeFrame(server, "Valid");
	ClientShutdown();
}

// Every type of command, without any content or claiming to be bigger than any valid command.
// The client must not wait for this data, or use the command
void Test_InvalidSize()
{
	const Internal::CmdHeader::eCommands types[] = {
		Internal::CmdHeader::eCommands::Texture,	Internal::CmdHeader::eCommands::Input,		Internal::CmdHeader::eCommands::DrawFrame,
		Internal::CmdHeader::eCommands::Background,	Internal::CmdHeader::eCommands::Clipboard,	Internal::CmdHeader::eCommands::ClientName};
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	for(Internal::CmdHeader::eCommands type : types)
	{
		for(uint32_t claimedSize : {static_cast<uint32_t>(sizeof(Internal::CmdHeader)), 0xFFFFFFFFu})
		{
			Connect(server);
			ExchangeFrame(server, "A");
			REQUIRE(server.SendHeader(type, claimedSize));
			const bool bRefused = WaitUntil([](){ return !NetImgui::IsConnected(); }, 2000);
			if( !bRefused ){
				printf("         Problem with command type %i of size %u\n", static_cast<int>(type), claimedSize);
			}
			CHECK(bRefused);
			CHECK(NetImgui::gpClientInfo->mPendingClipboardIn.IsNull() && NetImgui::gpClientInfo->mPendingInputIn.IsNull());
			DrawFrame([](){ DrawWindow("Local"); });
		}
	}
	ClientShutdown();
}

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
// TESTS : Changes of state (compression, textures, connection)
//=================================================================================================

// Content must be the same with and without compression, including right after changing the mode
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

// Textures replaced or destroyed while disconnected, after losing a connection that hadn't sent them all.
// The next server must only receive what still exists
void Test_TextureOfflineChange()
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

// Server applies its own display size and font scale while connected, program must get its settings back
void Test_LocalSettings()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());
	DrawFrame([](){ DrawWindow("Local"); });
	const float localFontScale = ImGui::GetStyle().FontScaleDpi;

	// Server only wants 1 frame per 10 seconds, to also have frames skipped by the client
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

// Connection changed by the content being drawn (a 'Disconnect' button for example), in the middle of a frame.
// The frame must complete normally, and the program get its settings back on the next one
void ConnectionChangeInFrame(bool bUseHooks)
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());

	auto drawFrame = [bUseHooks](auto drawContent)
	{
		if( bUseHooks ){
			ImGui::NewFrame();
			drawContent();
			ImGui::Render();
			ClientUpdateTextures();
		}
		else{
			DrawFrame(drawContent);
		}
	};
	auto checkLocalFrame = [&drawFrame]()
	{
		CHECK(!NetImgui::IsDrawing());
		CHECK(!NetImgui::IsConnected());
		bool bIsRemote = true;
		drawFrame([&](){ bIsRemote = NetImgui::IsDrawingRemote(); DrawWindow("Local"); });
		CHECK(!bIsRemote);
		CHECK(!NetImgui::gpClientInfo->IsContextOverriden());
		CHECK(ImGui::GetIO().DisplaySize.x == kLocalDisplaySize.x);
		CHECK(ImGui::GetIO().DisplaySize.y == kLocalDisplaySize.y);
	};

	// Disconnect while drawing, more than once to make sure that nothing is left from the previous time
	for(int i(0); i<2; ++i)
	{
		Connect(server);
		bool bIsRemote = false;
		drawFrame([&]()
		{
			bIsRemote = NetImgui::IsDrawingRemote();
			DrawWindow("Remote");
			NetImgui::Disconnect();
			DrawWindow("Remote");
		});
		CHECK(bIsRemote);
		checkLocalFrame();
	}

	// Connect again while drawing for the current connection
	Connect(server);
	drawFrame([&](){ DrawWindow("Remote"); REQUIRE(ClientConnect(server)); });
	REQUIRE(server.AcceptAndHandshake());
	REQUIRE(WaitUntil([](){ return NetImgui::IsConnected(); }));
	SendInput(server);
	const uint32_t frameCount = server.mFrameCount;
	CHECK(WaitUntil([&]()
	{
		drawFrame([](){ DrawWindow("Remote"); });
		server.Update();
		return server.mFrameCount > frameCount;
	}));
	drawFrame([](){ NetImgui::Disconnect(); });
	checkLocalFrame();
	ClientShutdown();
}
void Test_ConnectionChangeInFrame()			{ ConnectionChangeInFrame(false); }
void Test_ConnectionChangeInFrameHooks()	{ ConnectionChangeInFrame(true); }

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

// The communication thread only sleeps when there is no activity, a server not reading must not count as one
void Test_SendServerNotReading()
{
	FakeServer server;
	ClientStartup();
	REQUIRE(server.Listen());

	// Sending without a communication thread, to check what each of its steps reports
	Internal::Client::ClientInfo client;
	client.mpSocketComs		= Network::Connect("127.0.0.1", server.mPort);
	REQUIRE(client.mpSocketComs.load());
	REQUIRE(server.Accept());

	const std::string text(32*1024*1024, 'x'); // More than the network can buffer
	Internal::CmdClipboard* pClipboard = Internal::CmdClipboard::Create(text.c_str());
	client.mPendingClipboardOut.Assign(pClipboard);
	CHECK(Internal::Client::Communications_Outgoing(client));	// Command queued
	CHECK(WaitUntil([&](){ return !Internal::Client::Communications_Outgoing(client); }));
	CHECK(client.mPendingSend.IsPending());

	// Everything is sent once the server reads again
	CHECK(WaitUntil([&](){ Internal::Client::Communications_Outgoing(client); server.Update(); return server.mClipboard == text; }));
	Network::Disconnect(client.mpSocketComs.exchange(nullptr));
	ClientShutdown();
}

//=================================================================================================
// LIST OF TESTS
//=================================================================================================
const Test kTests[] =
{
	{"Connect",						Test_Connect,						"Connect to a server, exchange names and ask for the focus", kExit_Success},
	{"Reconnect",					Test_Reconnect,						"Connect again after a disconnect by either side", kExit_Success},
	{"Frame",						Test_Frame,							"Server receives what was drawn, and only that", kExit_Success},
	{"Texture",						Test_Texture,						"Create, update and destroy textures, before and after connecting", kExit_Success},
	{"TextureIDCollision",			Test_TextureIDCollision,			"A program texture using the same ID as a Dear ImGui texture doesn't replace it", kExit_Success},
	{"File",						Test_File,						"Send a file, only to a server accepting them", kExit_Success},
	{"InputMouse",					Test_InputMouse,					"Mouse position, buttons and wheel are applied", kExit_Success},
	{"InputTap",					Test_InputTap,						"Click and key released before the client processed their press are not lost", kExit_Success},
	{"InputReconnect",				Test_InputReconnect,				"Inputs of a previous connection are never applied again", kExit_Success},
	{"InputKeys",					Test_InputKeys,						"Every key, modifier and gamepad stick is applied to the right one", kExit_Success},
	{"InputText",					Test_InputText,						"Text is received in order, without losing any character", kExit_Success},
	{"InputCallbacks",				Test_InputCallbacks,				"Program can intercept keys and characters, and is told of modifier changes once", kExit_Success},
	{"Clipboard",					Test_Clipboard,						"Clipboard is shared both ways, and local one is restored after disconnecting", kExit_Success},
	{"Background",					Test_Background,					"Background settings are sent on change, and to each new server", kExit_Success},
	{"ConnectFromApp",				Test_ConnectFromApp,				"Wait for a server connection, again after each disconnect", kExit_Success},
	{"ConnectFromAppPortTaken",		Test_ConnectFromAppPortTaken,		"Wait for a server connection on the next port available, when the wanted one is taken", kExit_Success},
	{"ConnectFromAppTakeover",		Test_ConnectFromAppTakeover,		"Connected client only accepts another server when allowed to", kExit_Success},
	{"ConnectIPv6",					Test_ConnectIPv6,					"Connect both ways over IPv6, while still accepting IPv4", kExit_Success},
	{"TextureTakeover",				Test_TextureTakeover,				"New server taking over receives every existing texture", kExit_Success},
	{"TextureQuickReconnect",		Test_TextureQuickReconnect,			"New server receives every existing texture, without a frame drawn while disconnected", kExit_Success},
	{"InvalidCommand",				Test_InvalidCommand,				"Unexpected commands are ignored, and interrupted ones end the connection", kExit_Success},
	{"InvalidHandshake",			Test_InvalidHandshake,				"Invalid answers to a connection are refused", kExit_Success},
	{"InvalidSize",					Test_InvalidSize,					"Commands with an impossible size end the connection", kExit_Success},
	{"InvalidKeyCount",				Test_InvalidKeyCount,				"Never uses more characters than an input command can hold", kExit_Success},
	{"CompressionToggle",			Test_CompressionToggle,				"Same content with or without compression, and when switching between them", kExit_Success},
	{"TextureReplaceConnected",		Test_TextureReplaceConnected,		"Replaced textures are released while connected", kExit_Success},
	{"TextureReplaceDisconnected",	Test_TextureReplaceDisconnected,	"Replaced textures are released while disconnected", kExit_Success},
	{"TextureDestroyConnected",		Test_TextureDestroyConnected,		"Destroyed textures are released while connected", kExit_Success},
	{"TextureDestroyDisconnected",	Test_TextureDestroyDisconnected,	"Destroyed textures are released while disconnected", kExit_Success},
	{"TextureOfflineChange",		Test_TextureOfflineChange,			"Textures changed while disconnected are released, next server only gets the existing ones", kExit_Success},
	{"LocalSettings",				Test_LocalSettings,					"Local display settings are restored after a disconnect, even with skipped frames", kExit_Success},
	{"ConnectionChangeInFrame",		Test_ConnectionChangeInFrame,		"Connection can be changed while drawing, using NetImgui NewFrame/EndFrame", kExit_Success},
	{"ConnectionChangeInFrameHooks",Test_ConnectionChangeInFrameHooks,	"Connection can be changed while drawing, using Dear ImGui NewFrame/Render", kExit_Success},
	{"ConnectThenShutdown",			Test_ConnectThenShutdown,			"Shutdown waits for a communication thread that is still starting", kExit_Success},
	{"DisconnectSilentServer",		Test_DisconnectSilentServer,		"Disconnecting never waits on a server that does not answer", kExit_Success},
	{"SendServerNotReading",		Test_SendServerNotReading,			"A server that is not reading leaves the communication thread idle", kExit_Success},
};

} // namespace NetImguiTest

int main(int argc, char** argv)
{
	return NetImguiTest::UnitTestMain(argc, argv, NetImguiTest::kTests);
}
