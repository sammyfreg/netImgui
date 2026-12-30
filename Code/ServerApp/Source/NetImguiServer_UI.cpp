#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS	// 'localtime' may be unsafe
#endif
#include <stdio.h>
#include <time.h>
#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <NetImgui_Api.h>
#include <Private/NetImgui_CmdPackets.h>

#include "NetImguiServer_App.h"
#include "NetImguiServer_UI.h"
#include "NetImguiServer_RemoteClient.h"
#include "NetImguiServer_Config.h"
#include "NetImguiServer_Network.h"

#define STB_IMAGE_IMPLEMENTATION
#include "../ThirdParty/stb_image.h"
#undef STB_IMAGE_IMPLEMENTATION

namespace NetImguiServer { namespace UI
{

constexpr uint32_t			kClientRemoteInvalid				= 0xFFFFFFFF;
constexpr char				kNetImguiURL[]						= "https://github.com/sammyfreg/netImgui";
const char*					kDataSizeUnits[]					= {"B", "KB", "MB", "GB"};
static const ImVec4		kColorBGClear							= ImVec4(0.8f,0.8f,0.8f, 1.f);	// Background color of the main Server window
static const ImVec4		kColorBGTint							= ImVec4(1.f, 1.f, 1.f, 1.f);	// Tint applied to the main server window bg logo
static const ImVec4			kColorTitle							= ImVec4(0.3f,1.0f,0.3f,1.f);	// Various Server title content color
static const ImVec4			kColorContent						= ImVec4(0.7f,0.75f,0.7f,1.f);	// Various Server text content color
static const ImVec4			kColorLogText						= ImVec4(1.0f,1.0f,1.0f,1.f);	// Log window text color
static const ImVec4			kColorError							= ImVec4(1.0f,0.4f,0.4f,1.f);	// Log errors color
static const ImVec4			kColorConfig						= ImVec4(0.5f,0.8f,1.0f,1.f);	// Clients list, configurations color
static const ImVec4			kColorConnection					= ImVec4(0.7f,1.0f,0.25f,1.f);	// Clients list, connected clients color
static ImGuiID				gMainDockID						= 0;
static float				gDisplayFPS							= 30.f;
static auto					gLastUIUpdate						= std::chrono::steady_clock::now();
static App::ServerTexture*	gpBackgroundTexture;
static int					gTabSelect_FrameCount				= 0;

static uint32_t							gPopup_ConfirmDisconnect_ClientIdx	= kClientRemoteInvalid;
static uint32_t							gPopup_ConfirmDelete_ConfigIdx		= NetImguiServer::Config::Client::kInvalidRuntimeID;
static bool								gPopup_AboutNetImgui_Show			= false;
static bool								gPopup_ServerConfig_Show			= false;
static NetImguiServer::Config::Client*	gPopup_ClientConfig_pConfig			= nullptr;

constexpr size_t						kLogCountMax						= 1000;	// Oldest log entries are dropped past this count
struct LogEntry
{
	std::string	mTime;
	std::string	mType;
	std::string	mMessage;
};
static std::deque<LogEntry>				gLogEntries;
static std::mutex						gLogLock;

//=================================================================================================
// Add an entry to the 'Log' window. Can be called from any thread
//=================================================================================================
void Log(eLogType type, const char* format, ...)
{
	std::lock_guard<std::mutex> guard(gLogLock);
	char zTime[16], zMessage[512];
	const time_t timeNow = time(nullptr);
	strftime(zTime, sizeof(zTime), "%H:%M:%S", localtime(&timeNow));
	va_list args;
	va_start(args, format);
	vsnprintf(zMessage, sizeof(zMessage), format, args);
	va_end(args);
	const char* zType = type == eLogType::Error ? "Error" : "Info";
	printf("%s\t%s\t%s\n", zTime, zType, zMessage);

	// Connection attempts can fail repeatedly, only keep the latest of identical messages
	if( !gLogEntries.empty() && gLogEntries.back().mMessage == zMessage ){
		gLogEntries.pop_back();
	}
	gLogEntries.push_back({zTime, zType, zMessage});
	if( gLogEntries.size() > kLogCountMax ){
		gLogEntries.pop_front();
	}
}

//=================================================================================================
// Convert a memory size to a displayable value
//=================================================================================================
uint8_t ConvertDataAmount(uint64_t& dataSize)
{
	uint8_t outUnitIdx	= 0;
	for(size_t i(0); i<IM_ARRAYSIZE(kDataSizeUnits); ++i)
	{
		outUnitIdx	+= dataSize >= 1024 * 100 ? 1 : 0;
		dataSize	/= outUnitIdx > i ? 1024 : 1;
	}
	return outUnitIdx;
}

//=================================================================================================
// Texture displayed in the background of the main window
//=================================================================================================
const App::ServerTexture* GetBackgroundTexture()
{
	return gpBackgroundTexture;
}

//=================================================================================================
// Fill current window with our main background picture
//=================================================================================================
void DrawCenteredBackground(const App::ServerTexture* Texture, const ImVec4& Tint)
{
	if( Texture && Texture->IsValid() )
	{
		const ImVec2 savedPos	= ImGui::GetCursorPos();
		const ImVec2 areaSize	= ImGui::GetContentRegionAvail();
		const float ratioH		= static_cast<float>(Texture->mTexData.Width) / areaSize.x;
		const float ratioV		= static_cast<float>(Texture->mTexData.Height) / areaSize.y;
		float bgSizeX			= ratioH > ratioV ? areaSize.x : areaSize.y * static_cast<float>(Texture->mTexData.Width) / static_cast<float>(Texture->mTexData.Height);
		float bgSizeY			= ratioH < ratioV ? areaSize.y : areaSize.x * static_cast<float>(Texture->mTexData.Height) / static_cast<float>(Texture->mTexData.Width);
		float uvOffsetX			= (areaSize.x - bgSizeX) / 2.f;
		float uvOffsetY			= (areaSize.y - bgSizeY) / 2.f;
		ImTextureRef texRef		= const_cast<ImTextureData&>(Texture->mTexData).GetTexRef(); //Note: method does not modify object, but wasn't marked 'const'
		ImGui::SetCursorPos(ImVec2(savedPos.x+uvOffsetX, savedPos.y+uvOffsetY));
		ImGui::ImageWithBg(texRef, ImVec2(bgSizeX, bgSizeY), ImVec2(0, 0), ImVec2(1, 1), ImVec4(0,0,0,0), Tint);
		ImGui::SetCursorPos(savedPos);
	}
}

//=================================================================================================
// If last Imgui item is hovered, display info on the provided remote client
//=================================================================================================
void ClientInfoTooltip(const RemoteClient::Client& Client)
{
	if (ImGui::IsItemHovered())
	{
		NetImguiServer::Config::Client config;
		float width			= ImGui::CalcTextSize("Config  ").x;
		auto elapsedTime	= std::chrono::steady_clock::now() - Client.mConnectedTime;
		int tmSec			= static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(elapsedTime).count() % 60);
		int tmMin			= static_cast<int>(std::chrono::duration_cast<std::chrono::minutes>(elapsedTime).count() % 60);
		int tmHour			= static_cast<int>(std::chrono::duration_cast<std::chrono::hours>(elapsedTime).count());
		bool validConfig	= NetImguiServer::Config::Client::GetConfigByID(Client.mClientConfigID, config);

		uint64_t rxData(Client.mStatsDataRcvdPrev);
		uint64_t txData(Client.mStatsDataSentPrev);
		uint8_t txUnitIdx = ConvertDataAmount(txData);
		uint8_t rxUnitIdx = ConvertDataAmount(rxData);

		ImGui::BeginTooltip();
		ImGui::TextUnformatted("Name");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s", Client.mInfoName);
		ImGui::TextUnformatted("Config");	ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s", validConfig ? config.mClientName : "None");
		ImGui::TextUnformatted("Host");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s", Client.mConnectHost);
		ImGui::TextUnformatted("Port");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %i", Client.mConnectPort);
		ImGui::TextUnformatted("ImGui");	ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s", Client.mInfoImguiVerName);
		ImGui::TextUnformatted("Time");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %03ih%02i:%02i", tmHour,tmMin,tmSec );
		ImGui::TextUnformatted("Fps");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %04.1f", Client.mbIsVisible ? 1000.f/Client.mStatsDrawElapsedMs : 0.f);
		ImGui::TextUnformatted("Data");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": (Rx) %7i KB/s \t(Tx) %7i KB/s", Client.mStatsRcvdBps/1024, Client.mStatsSentBps/1024);
		ImGui::NewLine();					ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": (Rx) %7i %s   \t(Tx) %7i %s", static_cast<int>(rxData), kDataSizeUnits[rxUnitIdx], static_cast<int>(txData), kDataSizeUnits[txUnitIdx]);
		ImGui::EndTooltip();
	}
}

//=================================================================================================
// Open a modal popup on top of other windows, centered in the current viewport when it appears.
// Returns true when the popup content should be drawn, followed by 'ImGui::EndPopup()'
//=================================================================================================
bool BeginCenteredPopup(const char* title, bool* pOpen)
{
	ImGuiWindowClass windowClass;
	windowClass.ViewportFlagsOverrideSet	= ImGuiViewportFlags_TopMost;
	ImGui::SetNextWindowClass(&windowClass);

	// Pivot of (0.5,0.5) centers the popup, even the first time when its size is not yet known
	const ImVec2 center						= ImGui::GetWindowViewport()->GetCenter();
	ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	ImGui::OpenPopup(title);
	return ImGui::BeginPopupModal(title, pOpen, ImGuiWindowFlags_AlwaysAutoResize);
}

//=================================================================================================
// When a Remote Client request is made, first makes sure to confirm with user
//=================================================================================================
void Popup_ConfirmDisconnect()
{
	bool pendingDisconnectOpen(gPopup_ConfirmDisconnect_ClientIdx != kClientRemoteInvalid);
	if (pendingDisconnectOpen)
	{
		RemoteClient::Client& client			= RemoteClient::Client::Get(gPopup_ConfirmDisconnect_ClientIdx);
		bool wantExit							= ImGui::IsKeyPressed(ImGuiKey_Escape);

		if (BeginCenteredPopup("Confirmation##DEL", &pendingDisconnectOpen))
		{
			ImGui::NewLine();
			ImGui::TextUnformatted("Are you certain you want to disconnect\nfrom this client ?");
			ImGui::SetNextItemWidth(-1.0f);

			if (ImGui::BeginListBox("##", ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 2.f)))
			{
				ImGui::TextUnformatted(client.mInfoName);
				ImGui::EndListBox();
			}
			NetImguiServer::Config::Client config;
			if( NetImguiServer::Config::Client::GetConfigByID(client.mClientConfigID, config) && config.mConnectAuto ){
				ImGui::TextColored(kColorContent, "'Auto' is enabled on configuration '%s'.\nThis client will be connected again if it is still waiting for a server.", config.mClientName);
			}

			ImGui::NewLine();
			ImGui::Separator();
			if (ImGui::Button("Cancel", ImVec2(ImGui::GetContentRegionAvail().x / 2.f, 0)) || wantExit )
			{
				pendingDisconnectOpen		= false;
			}
			ImGui::SetItemDefaultFocus();

			ImGui::SameLine();
			if (ImGui::Button("Yes", ImVec2(ImGui::GetContentRegionAvail().x, 0)) && gPopup_ConfirmDisconnect_ClientIdx != kClientRemoteInvalid)
			{
				client.mbDisconnectPending	= true;
				pendingDisconnectOpen		= false;
				NetImguiServer::Config::Client::SetProperty_ConnectDelay(client.mClientConfigID); // Auto connect would otherwise be able to reconnect right away
			}
			ImGui::EndPopup();
		}
	}

	if( !pendingDisconnectOpen ){
		gPopup_ConfirmDisconnect_ClientIdx	= kClientRemoteInvalid;
	}
}

#if NETIMGUI_SERVER_APPROVAL_ENABLED
//=================================================================================================
// Ask the user before accepting an unknown client
//=================================================================================================
void Popup_ConfirmConnection()
{
	// Dear ImGui only supports 1 of these popups at a time, let the user finish with the other one
	const bool bOtherPopup =	gPopup_ConfirmDisconnect_ClientIdx != kClientRemoteInvalid || gPopup_AboutNetImgui_Show || gPopup_ServerConfig_Show ||
								gPopup_ConfirmDelete_ConfigIdx != NetImguiServer::Config::Client::kInvalidRuntimeID || gPopup_ClientConfig_pConfig != nullptr;
	static std::string sAddress;
	static std::chrono::steady_clock::time_point sShownTime;
	Network::ApprovalRequest request;
	if( bOtherPopup || !Network::GetApprovalRequest(request) ){
		sAddress.clear();
		return;
	}
	if( sAddress != request.mAddress ){
		sAddress	= request.mAddress;
		sShownTime	= std::chrono::steady_clock::now();
	}

	if( BeginCenteredPopup("New client##Approval", nullptr) )
	{
		const float width = ImGui::CalcTextSize("Address  ").x;
		ImGui::NewLine();
		ImGui::TextUnformatted("An unknown client wants to connect to this server.");
		ImGui::NewLine();
		ImGui::TextUnformatted("Address");	ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s", request.mAddress.c_str());
		ImGui::TextUnformatted("Host");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s", request.mHostName.c_str());
		ImGui::TextUnformatted("Name");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %s (picked by the client, not verified)", request.mClientName.c_str());
		ImGui::NewLine();
		ImGui::TextUnformatted("Once allowed, it can display its content, and receives what you type and copy while using it.");
		ImGui::TextUnformatted("Your answer applies to every client of this address, until the server is closed.");
		ImGui::NewLine();
		ImGui::Separator();

		// The popup can appear while the user is busy with something else, avoid an accidental answer:
		// no answer accepted at first, and never with the keyboard
		const bool bTooSoon = std::chrono::steady_clock::now() - sShownTime < std::chrono::milliseconds(750);
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
		ImGui::BeginDisabled(bTooSoon);
		if( ImGui::Button("Refuse", ImVec2(ImGui::GetContentRegionAvail().x / 2.f, 0)) ){
			Network::SetApproval(request.mAddress, false);
		}
		ImGui::SameLine();
		if( ImGui::Button("Allow", ImVec2(ImGui::GetContentRegionAvail().x, 0)) ){
			Network::SetApproval(request.mAddress, true);
		}
		ImGui::EndDisabled();
		ImGui::PopItemFlag();
		ImGui::EndPopup();
	}
}
#endif

//=================================================================================================
// Display information about NetImgui Server application
//=================================================================================================
void Popup_AboutNetImgui()
{
	if( gPopup_AboutNetImgui_Show )
	{
		if (BeginCenteredPopup("About NetImgui...", &gPopup_AboutNetImgui_Show))
		{
			ImGui::NewLine();
			ImGui::Text("Version : %s", NETIMGUI_VERSION);
			ImGui::NewLine();
			ImGui::Text("For more informations : ");

			ImGui::TextColored(ImColor(0.5f, 0.5f, 1.f,1.f), kNetImguiURL);

			ImGui::NewLine();
			ImGui::TextUnformatted("Note: Commandline can be used to connect to a Client.");
			ImGui::TextColored(kColorContent, "Syntax : (HostName);(HostPort)");
			ImGui::TextColored(kColorContent, "Example: netImgui_Server.exe 127.0.0.1;8889");
			ImGui::NewLine();
			ImGui::Separator();

			bool wantExit	= ImGui::IsKeyPressed(ImGuiKey_Escape);
			wantExit		|= ImGui::IsKeyPressed(ImGuiKey_Enter);
			if( ImGui::Button("Close", ImVec2(ImGui::GetContentRegionAvail().x, 0)) || wantExit)
				gPopup_AboutNetImgui_Show = false;
			ImGui::EndPopup();
		}
	}
}

//=================================================================================================
// Edit the Server configuration
//=================================================================================================
void Popup_ServerConfig()
{
	static int sEditPort					= -1;
	static float sEditRefreshFPSActive		= 0;
	static float sEditRefreshFPSInactive	= 0;
	static bool sEditCompressionEnable		= true;
	static bool sEditClipboardShare			= true;
	static int sEditServerFontSize			= 0;
	static float sSavedDPIScalePourcentage	= 0.f;
	static char sEditFileReceiveFolder[512]	= {};
	if( gPopup_ServerConfig_Show )
	{
		if( sEditPort == -1 ){
			sEditPort					= static_cast<int>(NetImguiServer::Config::Server::sPort);
			sEditRefreshFPSActive		= NetImguiServer::Config::Server::sRefreshFPSActive;
			sEditRefreshFPSInactive		= NetImguiServer::Config::Server::sRefreshFPSInactive;
			sEditCompressionEnable		= NetImguiServer::Config::Server::sCompressionEnable;
			sEditClipboardShare			= NetImguiServer::Config::Server::sClipboardShare;
			sEditServerFontSize			= (int)NetImguiServer::Config::Server::sFontSize;
			sSavedDPIScalePourcentage	= NetImguiServer::Config::Server::sDPIScaleRatio;
			NetImgui::Internal::StringCopy(sEditFileReceiveFolder, NetImguiServer::Config::Server::sFileReceiveFolder.c_str());
		}

		if (BeginCenteredPopup("Server Configuration", &gPopup_ServerConfig_Show))
		{
			ImGui::NewLine();

			// --- Port ---
			ImGui::TextUnformatted("Port waiting for connection requests");
			if (ImGui::InputInt("Port", &sEditPort, 1, 100, 0)) {
				sEditPort = std::min<int>(0xFFFF, std::max<int>(1, sEditPort));
			}
			ImGui::SameLine();
			if (ImGui::Button("Default")) {
				sEditPort = NetImgui::kDefaultServerPort;
			}

			// --- Refresh ---
			ImGui::SliderFloat("Active Window", &sEditRefreshFPSActive, 0.f, 60.f, "%2.f Fps" );
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip("How often we refresh content of *visible* and *focused* clients.\nNote: Lowering this will reduce network traffic.");
			}

			ImGui::SliderFloat("Inactive Window", &sEditRefreshFPSInactive, 0.f, 60.f, "%2.f Fps" );
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip("How often we refresh content of *visible* and *unfocused* clients.\nNote: Lowering this will reduce network traffic.");
			}

			// --- Font Size ---
			ImGui::SliderInt("Server UI Font size", &sEditServerFontSize, 8, 32, "%2i pts" );
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip("Font size for Server UI elements. This does not control the size of text of remote client content.");
			}

			// --- DPI Scale ---
			constexpr float kStepSize	= 5.f;
			float scalePourcentage		= NetImguiServer::Config::Server::sDPIScaleRatio * 100.f;
			ImGui::SliderFloat("DPI Scale Factor", &scalePourcentage, 0.f, 200.f, "%4.f %%");
			scalePourcentage								= round(scalePourcentage / kStepSize) * kStepSize;
			NetImguiServer::Config::Server::sDPIScaleRatio	= scalePourcentage / 100.f;
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Amount of Font scaling applied on high resolution monitors.\n(Helps with tiny text)");
			}

			// --- Files received ---
		#if SERVER_SENDFILE_ENABLED
			ImGui::InputText("File Receive Folder", sEditFileReceiveFolder, sizeof(sEditFileReceiveFolder));
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip(	"Where files sent by clients are saved by default, before adding the folder asked by the client.\n"
									"Can be relative to the server executable, or an absolute path.\n"
									"Note: You always confirm the final name and location of each file.");
			}
		#endif

			// --- Data Compression ---
			ImGui::Checkbox("Use Compression", &sEditCompressionEnable);
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip(	"Enable data compression between Client/Server communications.\n"
									"Greatly reduce bandwidth for a small CPU overhead on the client.\n"
									"Note: This setting can be overridden on client side.");
			}

		#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
			// --- Clipboard ---
			ImGui::Checkbox("Share Clipboard", &sEditClipboardShare);
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip(	"Copy/paste between this computer and the client in use.\n"
									"A client receives the clipboard content when you select, click or type in its window.\n"
									"Note: Content marked as private (by password managers) is never sent.");
			}
		#endif

			// --- Save/Cancel ---
			ImGui::NewLine();
			ImGui::Separator();
			bool wantExit				= ImGui::IsKeyPressed(ImGuiKey_Escape);
			gPopup_ServerConfig_Show	&= !ImGui::Button("Cancel", ImVec2(ImGui::GetContentRegionAvail().x / 2.f, 0)) && !wantExit;
			ImGui::SetItemDefaultFocus();
			ImGui::SameLine();
			// Save settings
			if (ImGui::Button("Save", ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
				NetImguiServer::Config::Server::sPort				= static_cast<uint32_t>(sEditPort);
				NetImguiServer::Config::Server::sRefreshFPSActive	= sEditRefreshFPSActive;
				NetImguiServer::Config::Server::sRefreshFPSInactive	= sEditRefreshFPSInactive;
				NetImguiServer::Config::Server::sCompressionEnable	= sEditCompressionEnable;
				NetImguiServer::Config::Server::sClipboardShare		= sEditClipboardShare;
				NetImguiServer::Config::Server::sFontSize			= (float)sEditServerFontSize;
				NetImguiServer::Config::Server::sFileReceiveFolder	= sEditFileReceiveFolder[0] ? sEditFileReceiveFolder : NetImguiServer::Config::Server::kFileReceiveFolderDefault;
				NetImguiServer::Config::Client::SaveAll();
				sSavedDPIScalePourcentage	= NetImguiServer::Config::Server::sDPIScaleRatio; // Keep the new value
				gPopup_ServerConfig_Show	= false;
			}

			ImGui::EndPopup();
		}
	}

	if( !gPopup_ServerConfig_Show )
	{
		// Restore settings changed live, however the popup was closed
		if( sEditPort != -1 ){
			NetImguiServer::Config::Server::sDPIScaleRatio = sSavedDPIScalePourcentage;
		}
		sEditPort = -1;
	}
}

//=================================================================================================
// Edit a new or existing client settings
//=================================================================================================
void Popup_ClientConfigEdit()
{
	bool bOpenEdit(gPopup_ClientConfig_pConfig != nullptr);
	if (bOpenEdit)
	{
		static bool sAnyItemWasActive	= false;	// Keep track if any item was in 'edit' mode the previous frame
		bool bSkipEscapeKey				= false;	// Ignore 'Esc key' when it was used to revert field change/stop editing a field

		if (BeginCenteredPopup("Edit Client Info", &bOpenEdit))
		{

			ImGui::NewLine();
			// --- Name ---
			ImGui::InputText("Display Name", gPopup_ClientConfig_pConfig->mClientName, sizeof(gPopup_ClientConfig_pConfig->mClientName));

			// --- IP Address ---
			ImGui::InputText("Host Name", gPopup_ClientConfig_pConfig->mHostName, sizeof(gPopup_ClientConfig_pConfig->mHostName));
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip("IP address (IPv4 or IPv6) or name of the host to reach");
			}

			// --- Port ---
			int port = static_cast<int>(gPopup_ClientConfig_pConfig->mHostPort);
			if( ImGui::InputInt("Host Port", &port, 1, 100, ImGuiInputTextFlags_None) ){
				gPopup_ClientConfig_pConfig->mHostPort = std::min<int>(0xFFFF, std::max<int>(1, port));
			}
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip("Port the client is waiting on. The next %i ports are also tried, since a client uses them when its port is taken.", NETIMGUI_CLIENT_PORT_RETRY);
			}
			ImGui::SameLine();
			if (ImGui::Button("Default")){
				gPopup_ClientConfig_pConfig->mHostPort = NetImgui::kDefaultClientPort;
			}

			// --- Auto ---
			ImGui::Checkbox("Auto Connect", &gPopup_ClientConfig_pConfig->mConnectAuto);
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Server automatically detect when this client is available and connect to it.");
			}

			// --- DPI Scale ---
			ImGui::Checkbox("DPI Scale", &gPopup_ClientConfig_pConfig->mDPIScaleEnabled);
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Text content will be scaled up on high resolution monitors for increased readability.");
			}

			// --- Takeover Config ---
			ImGui::Checkbox("Block Takeover", &gPopup_ClientConfig_pConfig->mBlockTakeover);
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Enabled this if you want to prevent other NetImguiServers to forcefully disconnect this client and take over the connection.");
			}

			// --- Shared Config ---
			if( NetImguiServer::App::HAL_GetUserSettingFolder() != nullptr ){
				bool isShared = gPopup_ClientConfig_pConfig->mConfigType == NetImguiServer::Config::Client::eConfigType::Shared;
				if( ImGui::Checkbox("Shared Config", &isShared) ){
					gPopup_ClientConfig_pConfig->mConfigType = isShared ? NetImguiServer::Config::Client::eConfigType::Shared : NetImguiServer::Config::Client::eConfigType::Pending;
				}
				if (ImGui::IsItemHovered()) {
					ImGui::SetTooltip("Client's settings are saved in 'Working Directory' by default.\nEnabling this option saves their settings in the 'User Directory', making it available no matter which folder the Server Application is launched from.");
				}
			}

			// --- Save/Cancel ---
			ImGui::NewLine();
			ImGui::Separator();
			bOpenEdit &= !ImGui::Button("Cancel", ImVec2(ImGui::GetContentRegionAvail().x/2.f, 0));
			ImGui::SetItemDefaultFocus();
			ImGui::SameLine();
			if (ImGui::Button("Save", ImVec2(ImGui::GetContentRegionAvail().x, 0))){
				NetImguiServer::Config::Client::SetConfig(*gPopup_ClientConfig_pConfig);
				NetImguiServer::Config::Client::SaveAll();
				bOpenEdit = false;
			}

			bSkipEscapeKey		= sAnyItemWasActive != ImGui::IsAnyItemActive();
			sAnyItemWasActive	= ImGui::IsAnyItemActive();
			ImGui::EndPopup();
		}

		bool wantExit	= !bSkipEscapeKey && ImGui::IsKeyPressed(ImGuiKey_Escape);
		bOpenEdit		&= !wantExit;
	}

	if( !bOpenEdit ){
		NetImgui::Internal::netImguiDeleteSafe(gPopup_ClientConfig_pConfig);
	}
}

//=================================================================================================
// Client Config Delete Confirmation
//=================================================================================================
void Popup_ClientConfigDelete()
{
	NetImguiServer::Config::Client config;
	bool bOpenDelConfirm(NetImguiServer::Config::Client::GetConfigByID(gPopup_ConfirmDelete_ConfigIdx, config));
	if( bOpenDelConfirm )
	{
		if (BeginCenteredPopup("Confirmation##DEL", &bOpenDelConfirm))
		{
			ImGui::NewLine();
			ImGui::TextUnformatted("Are you certain you want to remove\nthis client configuration ?");
			ImGui::SetNextItemWidth(-1.0f);
			if (ImGui::BeginListBox("##", ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 2.f)))
			{
				ImGui::TextUnformatted(config.mClientName);
				ImGui::EndListBox();
			}

			ImGui::NewLine();
			ImGui::Separator();
			bOpenDelConfirm &= !ImGui::Button("Cancel", ImVec2(ImGui::GetContentRegionAvail().x/2.f, 0));
			ImGui::SetItemDefaultFocus();

			ImGui::SameLine();
			if (ImGui::Button("Yes", ImVec2(ImGui::GetContentRegionAvail().x, 0))){
				NetImguiServer::Config::Client::DelConfig(gPopup_ConfirmDelete_ConfigIdx);
				NetImguiServer::Config::Client::SaveAll();
				bOpenDelConfirm = false;
			}
			ImGui::EndPopup();
		}

		bool wantExit	= ImGui::IsKeyPressed(ImGuiKey_Escape);
		bOpenDelConfirm &= !wantExit;
		if( !bOpenDelConfirm ){
			gPopup_ConfirmDelete_ConfigIdx = NetImguiServer::Config::Client::kInvalidRuntimeID;
		}
	}
}

//=================================================================================================
// Setuping the docking of our application
//=================================================================================================
void DrawImguiContent_SetupDocking()
{
	if (gMainDockID == 0 )
	{
		gMainDockID = ImGui::GetID("MainDockID");
	}

	// We are using the ImGuiWindowFlags_NoDocking flag to make the parent window not dockable into,
	// because it would be confusing to have two docking targets within each others.
	ImGuiViewport* viewport			= ImGui::GetMainViewport();
	ImGuiWindowFlags window_flags	= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground;
	window_flags					|= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
	window_flags					|= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
	ImGui::SetNextWindowPos(viewport->WorkPos);
	ImGui::SetNextWindowSize(viewport->WorkSize);
	ImGui::SetNextWindowViewport(viewport->ID);

	// Important: note that we proceed even if Begin() returns false (aka window is collapsed).
	// This is because we want to keep our DockSpace() active. If a DockSpace() is inactive,
	// all active windows docked into it will lose their parent and become undocked.
	// We cannot preserve the docking relationship between an active window and an inactive docking, otherwise
	// any change of dockspace/settings would lead to windows being stuck in limbo and never being visible.
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 4.f));
	ImGui::Begin("DockSpace", nullptr, window_flags);
	ImGui::PopStyleVar(3);
	DrawCenteredBackground(gpBackgroundTexture, kColorBGTint);
	if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_DockingEnable)
	{
		ImGui::DockSpace(gMainDockID, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
	}

	ImGui::End();
}

//=================================================================================================
// Display the log window, with some instructions when no connection detected
//=================================================================================================
void DrawImguiContent_Log()
{
	bool hasConnection(false);
	for(uint32_t i(0); i<RemoteClient::Client::GetCountMax(); ++i){
		hasConnection |= RemoteClient::Client::Get(i).mbIsConnected;
	}

	const NetImgui::Internal::CmdBackground background; // Same look as the default background of clients
	const float* bgColor	= background.mClearColor;
	const float* bgTint		= background.mTextureTint;
	ImGui::SetNextWindowDockID(gMainDockID, ImGuiCond_Once);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(bgColor[0], bgColor[1], bgColor[2], bgColor[3]));
	const bool isVisible	= ImGui::Begin("Log");
	ImGui::PopStyleColor();
	if (isVisible)
	{
		DrawCenteredBackground(gpBackgroundTexture, ImVec4(bgTint[0], bgTint[1], bgTint[2], bgTint[3]));
		ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.4f)); // Keep text readable over the background picture
		if (!hasConnection)
		{
			ImGui::BeginChild("Information", ImVec2(0.f, 0.f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
			ImGui::TextColored(kColorTitle, "%s", "Purpose:");
			ImGui::PushStyleColor(ImGuiCol_Text, kColorLogText);
			ImGui::TextWrapped("This 'NetImgui Server' application allows connection to clients running with the 'NetImGui Library.");
			ImGui::PopStyleColor();
			ImGui::NewLine();

			ImGui::TextColored(kColorTitle, "%s", "Instructions:");
			ImGui::PushStyleColor(ImGuiCol_Text, kColorLogText);
			ImGui::TextWrapped("There are 2 ways of establishing a connection between this Server and a Client.");
			ImGui::TextWrapped(" (A) The client can connect directly to this server, using 'NetImgui::ConnectToApp(...)' on port %i", NetImguiServer::Config::Server::sPort);
			ImGui::TextWrapped(" (B) The client can wait for a Server connection using 'NetImgui::ConnectFrom(...)' and adding the Client configuration on the Server.");
			ImGui::PopStyleColor();
			ImGui::NewLine();

			ImGui::TextColored(kColorTitle, "%s", "Note:");
			ImGui::PushStyleColor(ImGuiCol_Text, kColorLogText);
			ImGui::TextWrapped("'Multiple clients can be connected to this server. Each client window can be undocked and moved around independently.");
			ImGui::PopStyleColor();
			ImGui::EndChild();
		}

		std::lock_guard<std::mutex> guard(gLogLock);
		if (ImGui::Button("Copy to clipboard"))
		{
			std::string text;
			for(const LogEntry& entry : gLogEntries){
				text += entry.mTime + "\t" + entry.mType + "\t" + entry.mMessage + "\n";
			}
			ImGui::SetClipboardText(text.c_str());
		}
		ImGui::PushStyleColor(ImGuiCol_TableRowBg, ImVec4(1.f, 1.f, 1.f, 0.14f)); // Fully transparent by default, other rows use 'TableRowBgAlt'
		if (ImGui::BeginTable("LogEntries", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY))
		{
			ImGui::TableSetupScrollFreeze(0, 1); // Keep headers visible
			ImGui::TableSetupColumn("Time",		ImGuiTableColumnFlags_WidthFixed);
			ImGui::TableSetupColumn("Type",		ImGuiTableColumnFlags_WidthFixed);
			ImGui::TableSetupColumn("Message",	ImGuiTableColumnFlags_WidthStretch);
			ImGui::PushStyleColor(ImGuiCol_Text, kColorTitle);
			ImGui::TableHeadersRow();
			ImGui::PopStyleColor();
			for(const LogEntry& entry : gLogEntries)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, entry.mType == "Error" ? kColorError : kColorLogText);
				ImGui::TableNextColumn(); ImGui::TextUnformatted(entry.mTime.c_str());
				ImGui::TableNextColumn(); ImGui::TextUnformatted(entry.mType.c_str());
				ImGui::TableNextColumn(); ImGui::TextWrapped("%s", entry.mMessage.c_str());
				ImGui::PopStyleColor();
			}
			// Follow new entries, unless user scrolled up
			if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()){
				ImGui::SetScrollHereY(1.f);
			}
			ImGui::EndTable();
		}
		ImGui::PopStyleColor(2);
	}
	ImGui::End();
}

//=================================================================================================
// Share the clipboard between the Server and the client in use.
//	- To client:	Sent when the user selects, clicks or types in the client, if modified since the last
//					time. Never sent just because a client is connected, or selected without the user
//					asking for it, since the clipboard can contain passwords and other private content
//	- From client:	Only accepted while the client is visible, soon after the user clicked or typed in it.
//					Refused when something else was copied after that, to never replace what the user
//					is about to paste
// When refused, a client still gets back its own text, to be able to copy/paste inside of itself
//=================================================================================================
struct SharedClipboard
{
	std::string								mText;						// Empty when private
	bool									mbPrivate		= false;
	bool									mbFromClient	= false;
	uint64_t								mID				= 1;		// Incremented on each change of content
	std::chrono::steady_clock::time_point	mTime;						// When the user asked for this content
};
static SharedClipboard						gClipboard;
static std::chrono::steady_clock::time_point gClipboard_LastActionTime;		// When the user last pressed or released anything
static int									gClipboard_IgnoreSelect	= 0;	// Number of frames where the selection can change without the user asking for it

// If allowed by the build settings and the user
static bool Clipboard_IsShared()
{
#if NETIMGUI_SERVER_CLIPBOARD_ENABLED
	return Config::Server::sClipboardShare;
#else
	return false;
#endif
}

// Fetch the content of the Server clipboard, returns true when modified
static bool Clipboard_Refresh()
{
	const bool bPrivate	= NetImguiServer::App::HAL_IsClipboardPrivate();
	const char* text	= bPrivate ? nullptr : ImGui::GetClipboardText();
	text				= text ? text : "";
	if( bPrivate == gClipboard.mbPrivate && gClipboard.mText == text ){
		return false;
	}
	gClipboard.mText		= text;
	gClipboard.mbPrivate	= bPrivate;
	gClipboard.mbFromClient	= false;
	gClipboard.mTime		= std::chrono::steady_clock::now();
	gClipboard.mID++;
	return true;
}

// Process every change of content, before sending it to any client
void Clipboard_Update()
{
	// Not even read when not shared. A change is then still detected once shared again
	if( Clipboard_IsShared() && NetImguiServer::App::HAL_GetClipboardUpdated() ){
		Clipboard_Refresh();
	}

	// Includes the mouse buttons and gamepad. Selection can change on release (with Ctrl+Tab)
	for(int key(ImGuiKey_NamedKey_BEGIN); key < ImGuiKey_NamedKey_END; ++key)
	{
		if( ImGui::IsKeyDown(static_cast<ImGuiKey>(key)) || ImGui::IsKeyReleased(static_cast<ImGuiKey>(key)) ){
			gClipboard_LastActionTime = std::chrono::steady_clock::now();
			break;
		}
	}
	gClipboard_IgnoreSelect -= gClipboard_IgnoreSelect > 0 ? 1 : 0;

	for(uint32_t i(0); i<RemoteClient::Client::GetCountMax(); ++i)
	{
		RemoteClient::Client& client					= RemoteClient::Client::Get(i);
		NetImgui::Internal::CmdClipboard* pClipboardIn	= client.mbIsConnected ? client.mPendingClipboardIn.Release() : nullptr;
		if( pClipboardIn )
		{
			if( Clipboard_IsShared() && client.IsInUse() && client.mLastUserInputTime >= gClipboard.mTime )
			{
				ImGui::SetClipboardText(pClipboardIn->mContentUTF8.Get());
				Clipboard_Refresh();
				gClipboard.mbFromClient	= true;
				gClipboard.mTime		= client.mLastUserInputTime;
				client.mClipboardID		= gClipboard.mID;
			}
			else if( Clipboard_IsShared() )
			{
				Log(eLogType::Info, "Ignored a clipboard change from client '%s:%i', it wasn't in use", client.mConnectHost, client.mConnectPort);
				client.mClipboardID		= 0; // Gets the Server content back once used
			}
			client.mPendingClipboardOut.Assign(pClipboardIn);
		}
	}
}

// Send the content to the client of the current window, when the user is interacting with it.
// Note: Must be called before 'CaptureImguiInput', for a client to have the content before being asked to paste it
void Clipboard_Send(RemoteClient::Client& client)
{
	const auto timeNow		= std::chrono::steady_clock::now();
	const bool bUserInput	= client.IsUserInput();
	const bool bFocused		= client.mbIsVisible && ImGui::IsWindowFocused();
	const bool bSelected	= bFocused && !client.mbIsActive && gClipboard_IgnoreSelect == 0 && timeNow - gClipboard_LastActionTime < std::chrono::milliseconds(500);
	client.mLastUserInputTime	= bUserInput ? timeNow : client.mLastUserInputTime;
	client.mLastSelectTime		= bSelected ? timeNow : client.mLastSelectTime;

	// Text copied in another visible client (side by side), received after the user already moved on to this one
	const bool bFollow		= bFocused && gClipboard.mbFromClient && timeNow - std::max(client.mLastUserInputTime, client.mLastSelectTime) < std::chrono::seconds(10);
	if( Clipboard_IsShared() && (bUserInput || bSelected || bFollow) && client.mClipboardID != gClipboard.mID )
	{
		if( gClipboard.mbPrivate ){
			Log(eLogType::Info, "Clipboard isn't shared with client '%s:%i', its content is marked as private", client.mConnectHost, client.mConnectPort);
		}
		NetImgui::Internal::CmdClipboard* pClipboardOut = NetImgui::Internal::CmdClipboard::Create(gClipboard.mText.c_str());
		client.mPendingClipboardOut.Assign(pClipboardOut);
		client.mClipboardID = gClipboard.mID;
	}
}

//=================================================================================================
// Display the dockable window of each connected client we can interact with
//=================================================================================================
void DrawImguiContent_Clients()
{
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));

	//---------------------------------------------------------------------------------------------
	// Display each connected client window
	//---------------------------------------------------------------------------------------------
	bool hasNewWindow(false), hasFocusRequest(false);
	for(uint32_t i(0); i<RemoteClient::Client::GetCountMax(); ++i)
	{
		RemoteClient::Client& client	= RemoteClient::Client::Get(i);
		hasNewWindow					|= client.mbIsConnected && !client.mbWindowShown;
		hasFocusRequest					|= client.mbIsConnected && !client.mbWindowShown && client.mbFocusOnConnect;
	}
	if( hasNewWindow )
	{
		// Dear ImGui selects a newly docked window a frame after it appears, the wanted selection is restored after that
		for(uint32_t i(0); (hasFocusRequest || gTabSelect_FrameCount == 0) && i<RemoteClient::Client::GetCountMax(); ++i)
		{
			RemoteClient::Client& client	= RemoteClient::Client::Get(i);
			client.mbTabRestore				= client.mbIsConnected && (hasFocusRequest ? !client.mbWindowShown && client.mbFocusOnConnect : client.mbWindowShown && client.mbIsVisible);
		}
		gTabSelect_FrameCount	= 4;
		gClipboard_IgnoreSelect	= 8;	// Longer, for the restored selection to be applied
	}
	Clipboard_Update();

	for(uint32_t i(0); i<RemoteClient::Client::GetCountMax(); ++i)
	{
		RemoteClient::Client& client = RemoteClient::Client::Get(i);
		if( client.mbIsConnected )
		{
			NetImgui::Internal::CmdClientName* pClientName = client.mPendingClientNameIn.Release();
			if( pClientName ){
				client.SetName(pClientName->mClientName);
				netImguiDeleteSafe(pClientName);
			}

			client.mbWindowShown = true;
			ImGui::PushID(i);
			ImGui::SetNextWindowBgAlpha(1.0);
			ImGui::SetNextWindowDockID(gMainDockID, ImGuiCond_Once);
			bool bOpened		= true;
			client.mbIsVisible	= ImGui::Begin(client.mWindowID, &bOpened, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.f, 8.f));
			ClientInfoTooltip(client);
			ImGui::PopStyleVar(1);

			// Capture input to forward to remote client, and update drawing area size
			ImVec2 areaSize		= ImGui::GetContentRegionAvail();
			client.mAreaSizeX	= static_cast<uint16_t>(std::max<float>(8.f,areaSize.x)); // Prevents issue with render target of size 0
			client.mAreaSizeY	= static_cast<uint16_t>(std::max<float>(8.f,areaSize.y));
			Clipboard_Send(client);
			client.CaptureImguiInput();

			if( client.mbIsVisible )
			{
				// Display remote client drawing results
				if (client.mHAL_AreaTexture.Status == ImTextureStatus::ImTextureStatus_OK && areaSize.x > 0 && areaSize.y > 0)
				{
					// Add fake button to discard mouse input (prevent window moving when draging inside client area)
					ImVec2 savedPos			= ImGui::GetCursorPos();
					ImGui::InvisibleButton("canvas", areaSize, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
					ImGui::SetCursorPos(savedPos);

					// Display Client Context
					ImTextureRef clientFrameTexRef;
					clientFrameTexRef._TexData = &client.mHAL_AreaTexture;
					ImGui::Image(clientFrameTexRef, areaSize, ImVec2(0, HAL_API_RENDERTARGET_INVERT_Y ? 1 : 0), ImVec2(1, HAL_API_RENDERTARGET_INVERT_Y ? 0 : 1));

					if( ImGui::IsItemHovered() ){
						ImGui::SetMouseCursor(client.mMouseCursor);
					}
				}
			}
			ImGui::End();
			if(!bOpened && client.mbIsConnected )
			{
				gPopup_ConfirmDisconnect_ClientIdx = i;
			}
			ImGui::PopID();
		}
	}

	if( gTabSelect_FrameCount > 0 )
	{
		--gTabSelect_FrameCount;
		for(uint32_t i(0); i<RemoteClient::Client::GetCountMax(); ++i)
		{
			RemoteClient::Client& client = RemoteClient::Client::Get(i);
			if( client.mbIsConnected && client.mbTabRestore && !client.mbIsVisible ){
				ImGui::SetWindowFocus(client.mWindowID);
			}
		}
	}

	ImGui::PopStyleVar(3);
}

//=================================================================================================
// Colored circle at the start of a clients table line
//=================================================================================================
void DrawImguiContent_MainMenu_Clients_Status(const ImVec4& color)
{
	ImGui::PushStyleColor(ImGuiCol_CheckMark, color);
	ImGui::RadioButton("##Connected", true);
	ImGui::PopStyleColor();
	ImGui::SameLine();
}

//=================================================================================================
// Main Menu client table entry detail, for a client configuration (1 line in its table)
// Always available, no matter how many clients are currently connected with it
//=================================================================================================
void DrawImguiContent_MainMenu_Clients_Config(NetImguiServer::Config::Client& config)
{
	using eStatus = NetImguiServer::Config::Client::eStatus;
	ImGui::TableNextRow();
	ImGui::TableSetColumnIndex(0);

	// Name / Status
	const eStatus status	= config.mConnectStatus;
	const ImVec4 colorStatus= status == eStatus::ErrorVer	? ImVec4(1.f, 0.7f, 0.25f, 1.f)
							: status == eStatus::ErrorBusy	? ImVec4(1.f, 0.7f, 0.25f, 1.f)
							: status == eStatus::Available	? ImVec4(1.f, 0.9f, 0.1f, 1.f)
							: ImVec4(0.0f, 0.0f, 0.0f, 0.f);
	ImGui::BeginDisabled(config.IsReadOnly());
	DrawImguiContent_MainMenu_Clients_Status(colorStatus);
	ImGui::TextColored(kColorConfig, "%s", config.mClientName);
	ImGui::TableNextColumn();

	// Hostname info IP/Port
	ImGui::TextColored(kColorConfig, "%s : %u", config.mHostName, config.mHostPort);
	ImGui::TableNextColumn();

	// AutoConnect
	if (ImGui::Checkbox("##auto", &config.mConnectAuto)) {
		NetImguiServer::Config::Client::SetProperty_ConnectAuto(config.mRuntimeID, config.mConnectAuto);
		NetImguiServer::Config::Client::SaveAll();
	}
	if( ImGui::IsItemHovered() ){
		ImGui::SetTooltip("Toggle auto connection attempt on this client");
	}
	ImGui::TableNextColumn();

	// Delete / Edit
	if (ImGui::Button(" - ") )
	{
		gPopup_ConfirmDelete_ConfigIdx = config.mRuntimeID;
	}
	ImGui::SameLine();
	if ( ImGui::Button(" ... ") && !gPopup_ClientConfig_pConfig ) // Only 1 config edit at a time, otherwise need to handle properly to avoid mem leak
	{
		gPopup_ClientConfig_pConfig	= NetImgui::Internal::netImguiNew<NetImguiServer::Config::Client>(config);
	}
	ImGui::TableNextColumn();
	ImGui::EndDisabled();

	// Connection
	const float kButtonWidth = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), 500.f, 0.f, " Disconnect ").x;
	if( config.IsConnecting() )
	{
		ImGui::TextUnformatted("(Connecting)");
	}
	else if( config.IsTransient() )
	{
		ImGui::TextUnformatted("(Request)");
	}
	else if( status == eStatus::Disconnected || status == eStatus::Connected )
	{
		if( ImGui::Button("Connect", ImVec2(kButtonWidth, 0)) ){
			NetImguiServer::Config::Client::SetProperty_ConnectRequest(config.mRuntimeID, true, false);
		}
		if( config.IsConnected() ){
			ImGui::SetItemTooltip("Look for other clients using the same port or the next ones");
		}
	}
	else if( status == eStatus::Available )
	{
		if( ImGui::Button("Takeover", ImVec2(kButtonWidth, 0)) ){
			NetImguiServer::Config::Client::SetProperty_ConnectRequest(config.mRuntimeID, true, true);
		}
		ImGui::SetItemTooltip("Client already connected to another NetImguiServer, disconnect it and force connect this Server");
	}
	else if( status == eStatus::ErrorBusy )
	{
		ImGui::TextUnformatted("(In Use)");
		ImGui::SetItemTooltip("Client already connected to another NetImguiServer and doesn't allow taking over the connection");
	}
	else if( status == eStatus::ErrorVer )
	{
		ImGui::TextUnformatted("(Version)");
		ImGui::SetItemTooltip("Client is using a different network protocol than this NetImguiServer. Update the client code to match the Server.");
	}
}

//=================================================================================================
// Main Menu client table entry detail, for a connected client (1 line in its table)
// Same content no matter which side started the connection, nothing can be edited
//=================================================================================================
void DrawImguiContent_MainMenu_Clients_Connection(RemoteClient::Client& client)
{
	ImGui::TableNextRow();
	ImGui::TableSetColumnIndex(0);

	// Name / Status
	bool selected(false);
	DrawImguiContent_MainMenu_Clients_Status(kColorConnection);
	ImGui::PushStyleColor(ImGuiCol_Text, kColorConnection);
	if (ImGui::Selectable(client.mInfoName, &selected, ImGuiSelectableFlags_NoAutoClosePopups/* | ImGuiSelectableFlags_SpanAllColumns*/)) {
		ImGui::SetWindowCollapsed(client.mWindowID, false);
		ImGui::SetWindowFocus(client.mWindowID);
	}
	ImGui::PopStyleColor(); // Not applied to the tooltip
	ClientInfoTooltip(client);

	// Note: Configuration can be deleted while still connected to its clients
	NetImguiServer::Config::Client config;
	ImGui::SameLine();
	if( NetImguiServer::Config::Client::GetConfigByID(client.mClientConfigID, config) ){
		ImGui::TextColored(kColorConnection, "(%s #%u)", config.mClientName, client.mConfigClientNumber);
	}
	else{
		ImGui::TextColored(kColorConnection, "(No Config)");
	}
	ImGui::TableNextColumn();

	// Hostname info IP/Port (configuration could have been modified since the connection)
	ImGui::TextColored(kColorConnection, "%s : %i", client.mConnectHost, client.mConnectPort);
	if( ImGui::IsItemHovered() ){
		ImGui::SetTooltip("Communications assigned port: %i", client.mConnectPort);
	}

	// Connection (columns in between are only used by the configurations)
	ImGui::TableSetColumnIndex(4);
	const float kButtonWidth = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), 500.f, 0.f, " Disconnect ").x;
	if( !client.mbDisconnectPending && ImGui::Button("Disconnect", ImVec2(kButtonWidth, 0)) ){
		gPopup_ConfirmDisconnect_ClientIdx = client.mClientIndex;
	}
}

//=================================================================================================
// Start 1 of the clients tables, with its title in green as the name of the first column.
// They all use the same ID, making Dear ImGui keep their columns aligned (even after a resize)
//=================================================================================================
bool DrawImguiContent_MainMenu_Clients_BeginTable(const char* title, bool bConfigColumns)
{
	constexpr ImGuiTableFlags flags				= ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable;
	constexpr ImGuiTableColumnFlags flagsFixed	= ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize;
	if( !ImGui::BeginTable("##TableClients", 5, flags) ){
		return false;
	}

	ImGui::TableSetupColumn("Name",				ImGuiTableColumnFlags_WidthStretch);
	ImGui::TableSetupColumn("HostName (IP)",	ImGuiTableColumnFlags_WidthStretch);
	ImGui::TableSetupColumn("Auto",				flagsFixed);
	ImGui::TableSetupColumn("###Config",		flagsFixed | ImGuiTableColumnFlags_NoReorder);
	ImGui::TableSetupColumn("###Connection",	flagsFixed | ImGuiTableColumnFlags_NoReorder);

	// Same as 'ImGui::TableHeadersRow()', with some changes to the names
	ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
	for(int i(0); i<ImGui::TableGetColumnCount(); ++i)
	{
		if( ImGui::TableSetColumnIndex(i) )
		{
			const bool bShowName = i < 2 || bConfigColumns;
			ImGui::PushStyleColor(ImGuiCol_Text, i == 0 ? kColorTitle : ImGui::GetStyleColorVec4(ImGuiCol_Text));
			ImGui::PushID(i);
			ImGui::TableHeader(i == 0 ? title : bShowName ? ImGui::TableGetColumnName(i) : "");
			ImGui::PopID();
			ImGui::PopStyleColor();
		}
	}
	return true;
}

//=================================================================================================
// MainMenu Entry : Client
// Display the list of client configurations, followed by the list of connected clients
//=================================================================================================
void DrawImguiContent_MainMenu_Clients()
{
	int connectedClient(0);
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4,4));
	ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(4.f, 4.f));

	// Client configurations, each one staying available while connected to some clients
	if( DrawImguiContent_MainMenu_Clients_BeginTable("Config", true) )
	{
		NetImguiServer::Config::Client clientConfig;
		for (int i = 0; NetImguiServer::Config::Client::GetConfigByIndex(i, clientConfig); ++i)
		{
			ImGui::PushID(i);
			DrawImguiContent_MainMenu_Clients_Config(clientConfig);
			ImGui::PopID();
		}

		// Info about Server waiting on connection
		{
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(1.f, 0.35f, 0.35f, 1.f));
			ImGui::RadioButton("##ServerPortStatus", !NetImguiServer::Network::IsWaitingForConnection());
			ImGui::PopStyleColor();
			ImGui::SameLine();
			if( NetImguiServer::Network::IsWaitingForConnection() ){
				ImGui::Text("Waiting for clients on port: %i", static_cast<int>(NetImguiServer::Config::Server::sPort));
			}
			else{
				ImGui::Text("Unable to accept clients on port: %i", static_cast<int>(NetImguiServer::Config::Server::sPort));
			}
		}
		ImGui::EndTable();
	}

	// Button to create new client configs
	if( ImGui::Button("Add Client Config") && !gPopup_ClientConfig_pConfig )
	{
		gPopup_ClientConfig_pConfig = NetImgui::Internal::netImguiNew<NetImguiServer::Config::Client>();
	}
	if( ImGui::IsItemHovered() ){
		ImGui::SetTooltip(	"Clients configurations let this 'NetImgui Server' attempt connection to waiting clients (Server -> Client).\n"\
							"Clients without configuration can also connect directly to this server on port : %i (Server <- Client).", static_cast<int>(NetImguiServer::Config::Server::sPort));
	}
	ImGui::NewLine();

	// Connected clients, with or without a configuration
	if( DrawImguiContent_MainMenu_Clients_BeginTable("Connection", false) )
	{
		for (uint32_t i(0); i < RemoteClient::Client::GetCountMax(); ++i)
		{
			RemoteClient::Client& client = RemoteClient::Client::Get(i);
			if( client.mbIsConnected ){
				ImGui::PushID(i);
				DrawImguiContent_MainMenu_Clients_Connection(client);
				ImGui::PopID();
				++connectedClient;
			}
		}
		ImGui::EndTable();
	}
	ImGui::PopStyleVar(2);

	ImGui::TextUnformatted("Note:");
	ImGui::SameLine(); ImGui::TextColored(ImVec4(0.75f,0.75f,0.75f,1.f), "%i connected client(s)", connectedClient);
	if( connectedClient == 0 && ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip(	"Make sure your remote client either:"\
							"\n -Attempts connection to this server on port (%i)"\
							"\n -Waits connection from the server (after being added to client configs list)", NetImguiServer::Config::Server::sPort);
	}
}

//=================================================================================================
// Display some relevenant stats in the MainMenu bar
//=================================================================================================
void DrawImguiContent_MainMenu_Stats()
{
	uint32_t txKBs(0), rxKBs(0), connected(0);
	for(uint32_t i(0); i<RemoteClient::Client::GetCountMax(); ++i)
	{
		RemoteClient::Client& client	= RemoteClient::Client::Get(i);
		txKBs							+= client.mbIsConnected ? client.mStatsSentBps/1024 : 0;
		rxKBs							+= client.mbIsConnected ? client.mStatsRcvdBps/1024 : 0;
		connected						+= client.mbIsConnected ? 1 : 0;
	}

	float textWidth = ImGui::CalcTextSize("(Rx)0000KB/s  (Tx) 0000KB/s").x;
	ImGui::SameLine(0.f, ImGui::GetContentRegionAvail().x - textWidth);
	ImGui::TextColored(kColorContent, "(Rx) %4iKB/s  (Tx) %4iKB/s", rxKBs, txKBs);
	if (ImGui::IsItemHovered())
	{
		uint64_t txData(NetImguiServer::Network::GetStatsDataSent());
		uint64_t rxData(NetImguiServer::Network::GetStatsDataRcvd());
		uint8_t txUnitIdx = ConvertDataAmount(txData);
		uint8_t rxUnitIdx = ConvertDataAmount(rxData);
		ImGui::BeginTooltip();
		{
			float width = ImGui::CalcTextSize("Data Received  ").x;
			ImGui::TextUnformatted("Connections");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %i", connected);
			ImGui::TextUnformatted("Data Received");	ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %i %s", static_cast<int>(rxData), kDataSizeUnits[rxUnitIdx]);
			ImGui::TextUnformatted("Data Sent");		ImGui::SameLine(width); ImGui::TextColored(kColorContent, ": %i %s", static_cast<int>(txData), kDataSizeUnits[txUnitIdx]);
		}
		ImGui::EndTooltip();
	}
}

//=================================================================================================
// Generate the entries for the main menubar
//=================================================================================================
void DrawImguiContent_MainMenu()
{
	if( ImGui::BeginMainMenuBar() )
	{
		ImGui::SetNextWindowSize(ImVec2(ImGui::GetContentRegionAvail().x,0)); // Will let Menu popup content fill the screen width
		if (ImGui::BeginMenu("Clients"))
		{
			DrawImguiContent_MainMenu_Clients();
			ImGui::EndMenu();
		}

		gPopup_ServerConfig_Show	^= ImGui::MenuItem("Settings");
		gPopup_AboutNetImgui_Show	^= ImGui::MenuItem("About");
		DrawImguiContent_MainMenu_Stats();
		ImGui::EndMainMenuBar();
	}
}

//=================================================================================================
// Main entry point for rendering all of our NetImguiServer UI
//=================================================================================================
ImVec4 DrawImguiContent()
{
	constexpr float kHysteresis = 0.05f;
	float elapsedMicroS			= static_cast<float>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - gLastUIUpdate).count());
	gLastUIUpdate				= std::chrono::steady_clock::now();
	gDisplayFPS					= gDisplayFPS*(1.f-kHysteresis) + (1000000.f/elapsedMicroS)*kHysteresis;

	ImGui::PushFont(nullptr, NetImguiServer::Config::Server::sFontSize);
	Popup_ServerConfig();
	Popup_ClientConfigEdit();
	Popup_ClientConfigDelete();
	Popup_ConfirmDisconnect();
	Popup_AboutNetImgui();
#if NETIMGUI_SERVER_APPROVAL_ENABLED
	Popup_ConfirmConnection();
#endif

	DrawImguiContent_MainMenu();
	DrawImguiContent_SetupDocking();
	DrawImguiContent_Log(); // Before the clients, so they are the ones selected when appearing at the same time
	DrawImguiContent_Clients();
	//ImGui::ShowDemoWindow();
	ImGui::PopFont();

	return kColorBGClear;
}

//=================================================================================================
// Startup : Initialize resources used by out server UI
//=================================================================================================
bool Startup()
{
	int Width(0), Height(0), Channel(0);
	stbi_uc* pBGPixels = stbi_load("Background.png", &Width, &Height, &Channel, 4); // Always 4 channels, since uploaded as RGBA8
	if( pBGPixels )
	{
		// @Sammyfreg TODO : Support multiple format for Background
		NetImgui::Internal::CmdTexture cmdTexture;
		constexpr NetImgui::eTexFormat format	= NetImgui::eTexFormat::kTexFmtRGBA8;
		const uint32_t textureBytes				= NetImgui::GetTexture_BytePerImage(format, Width, Height);
		cmdTexture.mTextureClientID				= 0;
		cmdTexture.mFormat						= format;
		cmdTexture.mWidth						= static_cast<uint16_t>(Width);
		cmdTexture.mHeight						= static_cast<uint16_t>(Height);
		cmdTexture.mpTextureData.SetPtr((uint8_t*)pBGPixels);
		gpBackgroundTexture						= App::CreateTexture(cmdTexture, textureBytes);
		stbi_image_free(pBGPixels);
	}

	ImGui::GetStyle().WindowMenuButtonPosition						= ImGuiDir_Right;
	ImGui::GetStyle().TabBorderSize									= 1.f;
	ImGui::GetStyle().Colors[ImGuiCol_TabSelected]					= ImVec4(0.26f, 0.59f, 0.98f, 1.f);
	ImGui::GetStyle().Colors[ImGuiCol_TabSelectedOverline]			= ImVec4(1.f, 1.f, 1.f, 1.f);
	ImGui::GetStyle().Colors[ImGuiCol_TabDimmedSelected]			= ImGui::GetStyle().Colors[ImGuiCol_TabSelected];
	ImGui::GetStyle().Colors[ImGuiCol_TabDimmedSelectedOverline]	= ImGui::GetStyle().Colors[ImGuiCol_TabSelectedOverline];
	return true;
}

//=================================================================================================
// Shutdown : Free resources
//=================================================================================================
void Shutdown()
{
}

//=================================================================================================
// Return the current average FPS of UI refreshed (tied to GPU VSync setting of backend)
//=================================================================================================
float GetDisplayFPS()
{
	return gDisplayFPS;
}

}} // namespace NetImguiServer { namespace UI
