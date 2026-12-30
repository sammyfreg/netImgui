#include "NetImguiServer_App.h"
#include "NetImguiServer_RemoteClient.h"
#include "NetImguiServer_Config.h"
#include "NetImguiServer_UI.h"
#include <Private/NetImgui_CmdPackets.h>
#include <algorithm>

namespace NetImguiServer { namespace RemoteClient
{

static Client* gpClients		= nullptr;	// Table of all potentially connected clients to this server
static uint32_t gClientCountMax = 0;

//=================================================================================================
// ImDrawData wrapper Constructor
//=================================================================================================
NetImguiImDrawData::NetImguiImDrawData()
: mCommandList(nullptr)
{
	CmdListsCount	= 1;	// All draws collapsed in same CmdList
	CmdLists.push_back(&mCommandList);
}

//=================================================================================================
// Client Constructor
//=================================================================================================
Client::Client()
: mFileCancelCount(0)
, mPendingTextureReadIndex(0)
, mPendingTextureWriteIndex(0)
, mbIsFree(true)
, mbCompressionSkipOncePending(false)
, mbDisconnectPending(false)
, mClientConfigID(NetImguiServer::Config::Client::kInvalidRuntimeID)
{
}

//=================================================================================================
// Client Destructor
//=================================================================================================
Client::~Client()
{
	Uninitialize();
}

//=================================================================================================
// Receive a new DrawFrame command (Communication Thread)
//=================================================================================================
void Client::ReceiveDrawFrame(NetImgui::Internal::CmdDrawFrame* pFrameData)
{
	if( pFrameData->mCompressed )
	{
		if( mpFrameDrawPrev != nullptr && (mpFrameDrawPrev->mFrameIndex+1) == pFrameData->mFrameIndex ) {
			NetImgui::Internal::CmdDrawFrame* pUncompressedFrame = NetImgui::Internal::DecompressCmdDrawFrame(mpFrameDrawPrev, pFrameData);
			netImguiDeleteSafe( pFrameData );
			pFrameData = pUncompressedFrame;
			if( !pFrameData ){
				mpInvalidData		= "compressed frame";
				mbDisconnectPending = true;
			}
		}
		// Missing previous frame data
		// ignore this drawframe and request a new uncompressed one to be able to resume display
		else
		{
			mbCompressionSkipOncePending = true;
			netImguiDeleteSafe( pFrameData );
		}
	}

	// Draws pointing outside of their buffers
	if( pFrameData && !pFrameData->IsDrawsValid() ){
		mpInvalidData		= "frame";
		mbDisconnectPending = true;
		netImguiDeleteSafe( pFrameData );
	}

	netImguiDeleteSafe( mpFrameDrawPrev );
	if( pFrameData )
	{
		// Convert DrawFrame command to Dear Imgui DrawData,
		// and make it available for main thread to use in rendering
		ProcessCmdDrawFrame(pFrameData);

		// Update framerate
		constexpr float kHysteresis	= 0.025f; // Between 0 to 1.0
		auto elapsedTime			= std::chrono::steady_clock::now() - mLastDrawFrame;
		float elapsedMs				= static_cast<float>(std::chrono::duration_cast<std::chrono::microseconds>(elapsedTime).count()) / 1000.f;
		mStatsDrawElapsedMs			= mStatsDrawElapsedMs * (1.f-kHysteresis) + elapsedMs*kHysteresis;
		mLastDrawFrame				= std::chrono::steady_clock::now();
	}
}

//=================================================================================================
// Client and Server might not use the same RGBA32 format,
// shuffle bits around to match what is expected on the Server
//=================================================================================================
uint32_t Client::ConvertColor(uint32_t color) const
{
	if( mRGBA32_A_Mask == 0 ){
		return color; // Same format, no conversion needed
	}

	const uint32_t R	= (color >> mRGBA32_R_Shift) & 0xFF;
	const uint32_t G	= (color >> mRGBA32_G_Shift) & 0xFF;
	const uint32_t B	= (color >> mRGBA32_B_Shift) & 0xFF;
	const uint32_t A	= (color >> mRGBA32_A_Shift) & 0xFF;
	return (R<<IM_COL32_R_SHIFT) | (G<<IM_COL32_G_SHIFT) | (B<<IM_COL32_B_SHIFT) | (A<<IM_COL32_A_SHIFT);
}

//=================================================================================================
// Receive a new Texture command, and queue it for the main thread (Communication Thread)
//=================================================================================================
void Client::ReceiveTexture(NetImgui::Internal::CmdTexture* pTextureCmd)
{
	if( pTextureCmd )
	{
		// Texture pixels need the same color conversion as the vertices
		if( mRGBA32_A_Mask != 0 && pTextureCmd->mFormat == NetImgui::eTexFormat::kTexFmtRGBA8 )
		{
			uint32_t texDataSize	= pTextureCmd->mSize - sizeof(NetImgui::Internal::CmdTexture);
			uint32_t* pRGBACur		= reinterpret_cast<uint32_t*>(pTextureCmd->mpTextureData.Get());
			uint32_t* pRGBAEnd		= reinterpret_cast<uint32_t*>(pTextureCmd->mpTextureData.Get()+texDataSize);
			while( pRGBACur < pRGBAEnd )
			{
				*pRGBACur	= ConvertColor(*pRGBACur);
				++pRGBACur;
			}
		}

		// Wait for a free spot in the ring buffer
		while (mPendingTextureWriteIndex - mPendingTextureReadIndex >= IM_ARRAYSIZE(mpPendingTextures)) {
			// No spot will be freed when disconnecting, drop the command to let this thread terminate
			if( mbDisconnectPending ){
				NetImgui::Internal::netImguiDeleteSafe(pTextureCmd);
				return;
			}
			std::this_thread::yield();
		}

		uint64_t writeIndex				= mPendingTextureWriteIndex % IM_ARRAYSIZE(mpPendingTextures);
		mpPendingTextures[writeIndex]	= pTextureCmd;
		mPendingTextureWriteIndex		= mPendingTextureWriteIndex + 1;
	}
}

//=================================================================================================
// Process pending texture commands received from Client
//=================================================================================================
void Client::ProcessPendingTextureCmds()
{
	while( mPendingTextureReadIndex != mPendingTextureWriteIndex )
	{
		uint64_t readIndex								= mPendingTextureReadIndex % IM_ARRAYSIZE(mpPendingTextures);
		NetImgui::Internal::CmdTexture* pTextureCmd		= mpPendingTextures[readIndex];
		auto texIt										= mTextureTable.find(pTextureCmd->mTextureClientID);
		NetImguiServer::App::ServerTexture* serverTex	= texIt != mTextureTable.end() ? texIt->second : nullptr;

		bool isCreate			= pTextureCmd->mStatus == NetImgui::Internal::CmdTexture::eType::Create && pTextureCmd->mFormat != NetImgui::eTexFormat::kTexFmt_Invalid;
		bool isUpdate			= pTextureCmd->mStatus == NetImgui::Internal::CmdTexture::eType::Update && pTextureCmd->mFormat != NetImgui::eTexFormat::kTexFmtCustom;
		uint32_t texDataSize	= pTextureCmd->mSize - sizeof(NetImgui::Internal::CmdTexture);

		// Delete a texture on request or when creating new one with same ClientTextureID
		if( !isUpdate && serverTex )
		{
			serverTex->MarkForDelete();
			mTextureTable.erase(texIt);
		}

		// Add a texture
		if( isCreate )
		{
			serverTex = NetImguiServer::App::CreateTexture(*pTextureCmd, texDataSize);
			if( serverTex ){
				serverTex->mOwnerClientIndex = static_cast<int32_t>(mClientIndex);
				mTextureTable.insert({pTextureCmd->mTextureClientID, serverTex} );
			}
			else{
				UI::Log(UI::eLogType::Error, "Could not create a texture of client '%s' (format %i, size %ix%i)", mInfoName, static_cast<int>(pTextureCmd->mFormat), static_cast<int>(pTextureCmd->mWidth), static_cast<int>(pTextureCmd->mHeight));
			}
		}
		// Update a Texture
		else if(isUpdate && serverTex && serverTex->mTexData.Pixels != nullptr && serverTex->mTexData.Format == ImTextureFormat_RGBA32 && serverTex->mTexData.Status != ImTextureStatus::ImTextureStatus_WantDestroy && serverTex->mTexData.Status != ImTextureStatus::ImTextureStatus_Destroyed)
		{
			auto TexFormat = static_cast<NetImgui::eTexFormat>(pTextureCmd->mFormat);
			if( serverTex->mTexData.Width < (int)(pTextureCmd->mWidth + pTextureCmd->mOffsetX) ||
				serverTex->mTexData.Height < (int)(pTextureCmd->mHeight + pTextureCmd->mOffsetY) )
			{
				// Update bigger than texture should not happen, but left here as a precaution to avoid
				// memory corruption. Could happen if there's an error with client/server re-using a texture ID somehow
				UI::Log(UI::eLogType::Error, "Ignored a texture update of client '%s', bigger than the texture", mInfoName);
			}
			else
			{
				size_t SrcLineBytes		= NetImgui::GetTexture_BytePerLine(TexFormat, static_cast<uint32_t>(pTextureCmd->mWidth));
				const uint8_t* pDataSrc = pTextureCmd->mpTextureData.Get();
				for(int y(0); y < static_cast<int>(pTextureCmd->mHeight); ++y)
				{
					// Server textures are always RGBA32, while the received pixels can be in another format
					void* pDataDst = serverTex->mTexData.GetPixelsAt(static_cast<int>(pTextureCmd->mOffsetX), static_cast<int>(pTextureCmd->mOffsetY) + y);
					NetImguiServer::App::CopyTexturePixels_RGBA32(static_cast<uint32_t*>(pDataDst), &pDataSrc[y*SrcLineBytes], TexFormat, pTextureCmd->mWidth);
				}

				// No need to queue if status is _WantCreate
				if (serverTex->mTexData.Status != ImTextureStatus_WantCreate)
				{
					// Following code mostly copied from ImFontAtlasTextureBlockQueueUpload
					ImTextureData* tex	= &serverTex->mTexData;
					ImTextureRect req	= {	(unsigned short)pTextureCmd->mOffsetX, (unsigned short)pTextureCmd->mOffsetY,
											(unsigned short)pTextureCmd->mWidth, (unsigned short)pTextureCmd->mHeight };
					int new_x1			= ImMax(tex->UpdateRect.w == 0 ? 0 : tex->UpdateRect.x + tex->UpdateRect.w, req.x + req.w);
					int new_y1			= ImMax(tex->UpdateRect.h == 0 ? 0 : tex->UpdateRect.y + tex->UpdateRect.h, req.y + req.h);
					tex->UpdateRect.x	= ImMin(tex->UpdateRect.x, req.x);
					tex->UpdateRect.y	= ImMin(tex->UpdateRect.y, req.y);
					tex->UpdateRect.w	= (unsigned short)(new_x1 - tex->UpdateRect.x);
					tex->UpdateRect.h	= (unsigned short)(new_y1 - tex->UpdateRect.y);
					tex->UsedRect.x		= ImMin(tex->UsedRect.x, req.x);
					tex->UsedRect.y		= ImMin(tex->UsedRect.y, req.y);
					tex->UsedRect.w		= (unsigned short)(ImMax(tex->UsedRect.x + tex->UsedRect.w, req.x + req.w) - tex->UsedRect.x);
					tex->UsedRect.h		= (unsigned short)(ImMax(tex->UsedRect.y + tex->UsedRect.h, req.y + req.h) - tex->UsedRect.y);
					tex->Status			= ImTextureStatus_WantUpdates;
					tex->Updates.push_back(req);
				}
			}
		}
		NetImgui::Internal::netImguiDeleteSafe(pTextureCmd);
		mPendingTextureReadIndex = mPendingTextureReadIndex + 1;
	}
}

#if SERVER_SENDFILE_ENABLED
constexpr size_t	kPendingFileMax		= 16;	// Files of a client waiting on the user, refuse the next ones past this count
constexpr char		kFileCancelReason[]	= "Several files in a row were canceled, reconnect the client to accept its files again";
constexpr uint32_t	kFileCancelMax		= 3;	// Refuse files of a client without asking anymore, once the user canceled this many in a row

//=================================================================================================
// Replace characters that are invalid in a filename, or that can be used to mislead the user on
// what is about to be saved ('%' because file dialogs can expand environment variables, and
// invisible Unicode characters changing the text direction because they can hide the extension)
//=================================================================================================
static std::string GetSafeFilename(const char* filename)
{
	// Never keep any folder
	std::string safeName(filename);
	const size_t folderEnd = safeName.find_last_of("/\\");
	if( folderEnd != std::string::npos ){
		safeName.erase(0, folderEnd+1);
	}

	for(const char* hidden : {	"\xE2\x80\x8B", "\xE2\x80\x8C", "\xE2\x80\x8D", "\xE2\x80\x8E", "\xE2\x80\x8F",	// U+200B to U+200F
								"\xE2\x80\xAA", "\xE2\x80\xAB", "\xE2\x80\xAC", "\xE2\x80\xAD", "\xE2\x80\xAE",	// U+202A to U+202E
								"\xE2\x81\xA6", "\xE2\x81\xA7", "\xE2\x81\xA8", "\xE2\x81\xA9", "\xD8\x9C"})	// U+2066 to U+2069, U+061C
	{
		for(size_t pos = safeName.find(hidden); pos != std::string::npos; pos = safeName.find(hidden, pos)){
			safeName.replace(pos, strlen(hidden), "_");
		}
	}

	for(char& character : safeName)
	{
		if( static_cast<unsigned char>(character) < 0x20 || character == 0x7F || strchr("<>:\"|?*%", character) ){
			character = '_';
		}
	}

	// Windows ignores them, 'file.exe.' is the same as 'file.exe'
	while( !safeName.empty() && (safeName.back() == '.' || safeName.back() == ' ') ){
		safeName.pop_back();
	}
	return safeName.empty() ? "Unnamed" : safeName;
}

//=================================================================================================
// Only accept folders located under the receive folder. Refuses absolute paths (including
// network ones, since only looking at them can send the user credentials to another computer) and '..'
//=================================================================================================
static bool IsSafeFolder(const std::string& folder)
{
	if( folder.empty() ){
		return true;
	}
	if( folder[0] == '/' || folder[0] == '\\' || folder.find_first_of("<>:\"|?*%") != std::string::npos ){
		return false;
	}
	for(size_t start(0), end(0); start < folder.size(); start = end+1)
	{
		end							= std::min(folder.find_first_of("/\\", start), folder.size());
		const std::string name		= folder.substr(start, end-start);
		const bool bOnlyDots		= name.find_first_not_of(". ") == std::string::npos; // Spaces included, since Windows ignores the ones at the end
		if( bOnlyDots && !name.empty() && name != "." ){
			return false;
		}
	}
	return true;
}

//=================================================================================================
// Name picked by the user that needs a confirmation. Files of a blocked type never get here, unless
// the user gives them such a name. The other types are not blocked but can also run code or change
// settings. Can't list every type of a computer, others still have the Windows warning
//=================================================================================================
static bool IsRiskyFile(const std::string& path)
{
	static const char* const kRiskyExtensions[] = {
		".drv", ".ocx", ".efi", ".gadget", ".application", ".appref-ms", ".vsix",										// Programs and installers
		".psd1", ".ps1xml", ".psc1", ".py", ".pyw", ".pyc", ".pyz", ".sh", ".ahk",									// Scripts
		".url", ".scf", ".inf", ".hlp", ".job", ".theme", ".themepack", ".library-ms", ".search-ms", ".searchconnector-ms", ".settingcontent-ms", ".rdp",	// Shortcuts and settings
		".docm", ".dotm", ".xlsm", ".xltm", ".xlam", ".xlsb", ".pptm", ".potm", ".ppam", ".ppsm", ".sldm", ".iqy", ".slk", ".svg"};	// Documents with macros or scripts

	std::string name = path;
	name.erase(name.find_last_not_of(". ") + 1);			// Ignored by Windows
	for(char& character : name){
		character = character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
	}
	return	NetImgui::Internal::IsFileBlocked(path.c_str(), nullptr, 0) ||
			std::any_of(std::begin(kRiskyExtensions), std::end(kRiskyExtensions), [&](const char* risky){
				const size_t length = strlen(risky);
				return name.size() >= length && name.compare(name.size() - length, length, risky) == 0;
			});
}
#endif // SERVER_SENDFILE_ENABLED

//=================================================================================================
// Receive a file, and queue it for the main thread to ask the user (Communication Thread)
//=================================================================================================
void Client::ReceiveFile(NetImgui::Internal::CmdSendFile* pCmdFile)
{
#if SERVER_SENDFILE_ENABLED
	const char* refusedReason(nullptr);
	const uint64_t fileSizeMax			= mFileSizeMaxMB * NetImgui::Internal::kMegabyte;
	const std::string filename			= GetSafeFilename(pCmdFile->mFilename);
	const unsigned long long fileSize	= pCmdFile->mFileSize;
	const bool bBlocked					= NetImgui::Internal::IsFileBlocked(filename.c_str(), pCmdFile->mpFileData.Get(), pCmdFile->mFileSize);
	{
		std::lock_guard<std::mutex> guard(mPendingFilesLock);
		uint64_t pendingSize(pCmdFile->mSize);
		for(const NetImgui::Internal::CmdSendFile* pPendingFile : mPendingFiles){
			pendingSize += pPendingFile->mSize;
		}

		// Limits the memory a client can use, and prevents it from flooding the user with dialogs
		refusedReason	= fileSizeMax == 0													? "It isn't on the local network"
						: bBlocked															? "This type of file can run something on this computer, and is always blocked"
						: mFileCancelCount >= kFileCancelMax								? kFileCancelReason
						: mPendingFiles.size() >= kPendingFileMax							? "Too many files are already waiting"
						: pendingSize > NetImgui::Internal::GetCmdSize_SendFile(fileSizeMax)? "Files already waiting are too big"
																							: nullptr;
		if( !refusedReason ){
			// Logged before the main thread can process it
			UI::Log(UI::eLogType::Info, "Received file '%s' (%llu bytes) from client '%s:%i'", filename.c_str(), fileSize, mConnectHost, mConnectPort);
			mPendingFiles.push_back(pCmdFile);
			return;
		}
	}
	UI::Log(UI::eLogType::Error, "Refused file '%s' (%llu bytes) from client '%s:%i': %s", filename.c_str(), fileSize, mConnectHost, mConnectPort, refusedReason);
#endif
	NetImgui::Internal::netImguiDelete(pCmdFile);
}

//=================================================================================================
// Ask the user where to save the oldest file received from Client, then save it.
// Blocks the main thread while waiting on the user, communication threads keep running.
//=================================================================================================
bool Client::ProcessPendingFile()
{
#if SERVER_SENDFILE_ENABLED
	NetImgui::Internal::CmdSendFile* pCmdFile(nullptr);
	{
		std::lock_guard<std::mutex> guard(mPendingFilesLock);
		if( mPendingFiles.empty() ){
			return false;
		}
		pCmdFile = mPendingFiles.front();
		mPendingFiles.erase(mPendingFiles.begin());
	}

	const std::string filename			= GetSafeFilename(pCmdFile->mFilename);
	const unsigned long long fileSize	= pCmdFile->mFileSize;
	// Files received before the user was asked about the previous ones
	if( mFileCancelCount >= kFileCancelMax )
	{
		UI::Log(UI::eLogType::Error, "Refused file '%s' (%llu bytes) from client '%s:%i': %s", filename.c_str(), fileSize, mConnectHost, mConnectPort, kFileCancelReason);
	}
	else
	{
		// The client picks its own name, always show where it really comes from
		const bool bSafeFolder = IsSafeFolder(pCmdFile->mFolder);
		char zTitle[512];
		NetImgui::Internal::StringFormat(zTitle, "Save file '%s' (%llu bytes) received from '%s:%i' (%s)", filename.c_str(), fileSize, mConnectHost, mConnectPort, mInfoName);
		if( !bSafeFolder ){
			UI::Log(UI::eLogType::Error, "Ignored the folder asked by client '%s:%i' for file '%s', it must be relative to the receive folder", mConnectHost, mConnectPort, filename.c_str());
		}

		// The user can change the name in the dialog, look at the final one
		std::string path;
		bool bAccepted = App::HAL_SelectSaveFile(zTitle, Config::Server::sFileReceiveFolder.c_str(), bSafeFolder ? pCmdFile->mFolder : "", filename.c_str(), path);
		const char* cancelReason = "File dialog was canceled";
		if( bAccepted && IsRiskyFile(path) )
		{
			cancelReason = "User declined the warning about this type of file";
			const std::string message = "This type of file can run programs or change settings on this computer:\n" + path + "\n\n"
										"It was sent by '" + mConnectHost + ":" + std::to_string(mConnectPort) + "'. Only save it if you trust this client, and were expecting this file.\n\n"
										"Save it anyway?";
			bAccepted = App::HAL_ConfirmWarning("Save a potentially harmful file?", message.c_str());
		}

		if( !bAccepted )
		{
			mFileCancelCount++;
			UI::Log(UI::eLogType::Info, "File '%s' (%llu bytes) from client '%s:%i' not saved: %s", filename.c_str(), fileSize, mConnectHost, mConnectPort, cancelReason);
		}
		else
		{
			mFileCancelCount = 0;
			std::string error;
			if( App::HAL_SaveFile(path.c_str(), pCmdFile->mpFileData.Get(), pCmdFile->mFileSize, error) ){
				UI::Log(UI::eLogType::Info, "Saved file '%s' (%llu bytes) from client '%s:%i' to '%s'", filename.c_str(), fileSize, mConnectHost, mConnectPort, path.c_str());
			}
			else{
				UI::Log(UI::eLogType::Error, "Could not save file '%s' (%llu bytes) from client '%s:%i' to '%s': %s", filename.c_str(), fileSize, mConnectHost, mConnectPort, path.c_str(), error.c_str());
			}
		}
	}
	NetImgui::Internal::netImguiDelete(pCmdFile);
	return true;
#else
	return false;
#endif
}

//=================================================================================================
// The clipboard is only shared with a client that the user is interacting with. Being the selected
// window isn't enough, since a client can ask for it when connecting
//=================================================================================================
bool Client::IsUserInput()const
{
	if( !mbIsVisible ){
		return false;
	}

	// The window only gets the focus after the first click on it
	if( ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ){
		for(int button(0); button < ImGuiMouseButton_COUNT; ++button){
			if( ImGui::IsMouseClicked(button) ){
				return true;
			}
		}
	}

	if( ImGui::IsWindowFocused() ){
		for(int key(ImGuiKey_NamedKey_BEGIN); key < ImGuiKey_MouseLeft; ++key){
			if( ImGui::IsKeyPressed(static_cast<ImGuiKey>(key), false) ){
				return true;
			}
		}
	}
	return false;
}

bool Client::IsInUse()const
{
	constexpr auto kDuration = std::chrono::seconds(10); // Leaves time for a slow client to answer a 'copy' request
	return mbIsVisible && std::chrono::steady_clock::now() - mLastUserInputTime < kDuration;
}

//=================================================================================================
// Reset the client values, for a new connection
//=================================================================================================
void Client::Initialize()
{
	mConnectedTime			= std::chrono::steady_clock::now();
	mLastUpdateTime			= std::chrono::steady_clock::now() - std::chrono::hours(1);
	mLastDrawFrame			= std::chrono::steady_clock::now();
	mLastIncomingComTime	= std::chrono::steady_clock::now();
	mLastDrawFrameIndex		= 0;
	mStatsIndex				= 0;
	mStatsRcvdBps			= 0;
	mStatsSentBps			= 0;
	mStatsDrawElapsedMs		= 0.f;
	mStatsDataRcvd			= 0;
	mStatsDataSent			= 0;
	mStatsDataRcvdPrev		= 0;
	mStatsDataSentPrev		= 0;
	mbIsReleased			= false;
	mpInvalidData			= nullptr;
	mbConnectionLost		= false;
	mStatsTime				= std::chrono::steady_clock::now();
	mBGSettings				= NetImgui::Internal::CmdBackground();	// Assign background default value, until we receive first update from client
	mPendingRcv				= NetImgui::Internal::PendingCom();
	mPendingSend			= NetImgui::Internal::PendingCom();
	NetImgui::Internal::netImguiDeleteSafe(mpImguiDrawData);
	NetImgui::Internal::netImguiDeleteSafe(mpFrameDrawPrev);
}

//=================================================================================================
// Release the client resources and make it available for a new connection
//=================================================================================================
void Client::Uninitialize()
{
	NetImguiServer::App::HAL_DestroyRenderTarget(mpHAL_AreaRT, mHAL_AreaTexture);

	for( auto serverTexIt : mTextureTable )
	{
		if( serverTexIt.second ){
			serverTexIt.second->MarkForDelete();
		}
	}
	mTextureTable.clear();

	// Texture commands received but not processed yet
	while( mPendingTextureReadIndex != mPendingTextureWriteIndex ){
		NetImgui::Internal::netImguiDeleteSafe(mpPendingTextures[mPendingTextureReadIndex % IM_ARRAYSIZE(mpPendingTextures)]);
		mPendingTextureReadIndex = mPendingTextureReadIndex + 1;
	}

	// Files received but not saved yet
	for( NetImgui::Internal::CmdSendFile* pCmdFile : mPendingFiles ){
		NetImgui::Internal::netImguiDelete(pCmdFile);
	}
	mPendingFiles.clear();
	mFileCancelCount = 0;

	mPendingImguiDrawDataIn.Free();
	mPendingClipboardIn.Free();
	mPendingBackgroundIn.Free();
	mPendingClientNameIn.Free();
	mPendingInputOut.Free();
	mPendingClipboardOut.Free();

	NetImgui::Internal::netImguiDeleteSafe(mpImguiDrawData);
	NetImgui::Internal::netImguiDeleteSafe(mpPendingDrawData);
	NetImgui::Internal::netImguiDeleteSafe(mpFrameDrawPrev);
	if (mpBGContext) {
		ImGui::DestroyContext(mpBGContext);
		mpBGContext	= nullptr;
	}

	mInfoName[0]					= 0;
	mClientIndex					= 0;
	mClientConfigID					= NetImguiServer::Config::Client::kInvalidRuntimeID;
	mbCompressionSkipOncePending	= false;
	mbDisconnectPending				= false;
	mbIsConnected					= false;
	mbFocusOnConnect				= false;
	mbWindowShown					= false;
	mbTabRestore					= false;
	mBGNeedUpdate					= true;

	// Values specific to the previous client. Visibility and area size must be cleared too,
	// for the next client to be seen as displayed for the first time
	mbIsVisible						= false;
	mbIsActive						= false;
	mClipboardID					= 0;
	mLastUserInputTime				= std::chrono::steady_clock::time_point();
	mLastSelectTime					= std::chrono::steady_clock::time_point();
	mAreaSizeX						= 0;
	mAreaSizeY						= 0;
	mMouseWheelPos[0]				= 0.f;
	mMouseWheelPos[1]				= 0.f;
	mPendingInputChars.clear();
	mRGBA32_R_Shift					= 0;
	mRGBA32_G_Shift					= 0;
	mRGBA32_B_Shift					= 0;
	mRGBA32_A_Shift					= 0;
	mRGBA32_A_Mask					= 0;

	// Set last, this entry can be used by a new connection from now on
	mbIsFree						= true;
}

//=================================================================================================
// Used on communication thread to let main thread know this client resources should be deleted
//=================================================================================================
void Client::Release()
{
	mbIsReleased = true;
}

//=================================================================================================
// Window ID only depends on ClientIndex ('###'), so a name change keeps the window docked and open
//=================================================================================================
void Client::SetName(const char* name)
{
	NetImgui::Internal::StringCopy(mInfoName, name);
	for(char& character : mInfoName){
		character = character != 0 && static_cast<unsigned char>(character) < 0x20 ? ' ' : character; // No new line, to not add fake entries to the log
	}
	NetImguiServer::Config::Client clientConfig;
	if( NetImguiServer::Config::Client::GetConfigByID(mClientConfigID, clientConfig) ){
		NetImgui::Internal::StringFormat(mWindowID, "%s (%s #%u)###%i", mInfoName, clientConfig.mClientName, mConfigClientNumber, static_cast<int>(mClientIndex));
	}
	else{
		NetImgui::Internal::StringFormat(mWindowID, "%s###%i", mInfoName, static_cast<int>(mClientIndex));
	}
}

//=================================================================================================
// Allocate the table of clients
//=================================================================================================
bool Client::Startup(uint32_t clientCountMax)
{
	gClientCountMax = clientCountMax;
	gpClients		= new Client[clientCountMax];
	return gpClients != nullptr;
}

//=================================================================================================
// Release the table of clients
//=================================================================================================
void Client::Shutdown()
{
	gClientCountMax = 0;
	if (gpClients)
	{
		delete[] gpClients;
		gpClients = nullptr;
	}
}

//=================================================================================================
// Number of entries in the table of clients (connected or not)
//=================================================================================================
uint32_t Client::GetCountMax()
{
	return gClientCountMax;
}

//=================================================================================================
// Get a client from its index in the table
//=================================================================================================
Client& Client::Get(uint32_t index)
{
	bool bValid = gpClients && index < gClientCountMax;
	static Client sInvalidClient;
	assert( bValid );
	return bValid ? gpClients[index] : sInvalidClient;
}

//=================================================================================================
// Reserve an unused client entry (returns kInvalidClient when none available)
//=================================================================================================
uint32_t Client::GetFreeIndex()
{
	for (uint32_t i(0); i < gClientCountMax; ++i)
	{
		if( gpClients[i].mbIsFree.exchange(false) == true )
			return i;
	}
	return kInvalidClient;
}

//=================================================================================================
// Get the current Dear Imgui drawdata to use for this client rendering content
//=================================================================================================
NetImguiImDrawData*	Client::GetImguiDrawData(ImTextureID EmtpyTextureID)
{
	// DrawData's textures should now have been created, safe to use it
	if( mpPendingDrawData )
	{
		NetImgui::Internal::netImguiDeleteSafe( mpImguiDrawData );
		mpImguiDrawData		= mpPendingDrawData;
		mLastDrawFrameIndex	= mpImguiDrawData->mFrameIndex;
		mpPendingDrawData	= nullptr;
	}

	// Check if a new frame has been added. If yes, then take ownership of it.
	NetImguiImDrawData* pPendingDrawData = mPendingImguiDrawDataIn.Release();
	if( pPendingDrawData )
	{
		bool bHasPendingTextureUpdate(false);

		// When a new drawdata is available, need to convert the textureid from NetImgui Id
		// to the backend renderer format (texture view pointer).
		// Done here (in main thread) instead of when first received on the (com thread),
		// since 'mvTextures' can only be safely accessed on (main thread).
		for(int i(0); i<pPendingDrawData->CmdListsCount; ++i)
		{
			ImDrawList* pCmdList = pPendingDrawData->CmdLists[i];
			for(int drawIdx(0), drawCount(pCmdList->CmdBuffer.size()); drawIdx<drawCount; ++drawIdx)
			{
				uint64_t clientTexUserID	= pCmdList->CmdBuffer[drawIdx].TexRef._TexID;
				auto texIt					= mTextureTable.find(clientTexUserID);
				ImTextureRef serverTexRef	= EmtpyTextureID;
				if( texIt != mTextureTable.end() && texIt->second )
				{
					ImTextureData* texData			= &texIt->second->mTexData;
					serverTexRef					= texData->GetTexRef();
					texIt->second->mLastFrameUsed	= pPendingDrawData->mFrameIndex; // Needed to know when it is safe to release the texture resource
					bHasPendingTextureUpdate		|= texData->Status != ImTextureStatus::ImTextureStatus_OK;
				}
				pCmdList->CmdBuffer[drawIdx].TexRef	= serverTexRef;
			}
		}

		// DrawData contains textures with pending updates,
		// wait 1 frame to display it
		if( bHasPendingTextureUpdate )
		{
			mpPendingDrawData = pPendingDrawData;
		}
		// New valid DrawData, use it for display
		else
		{
			NetImgui::Internal::netImguiDeleteSafe( mpImguiDrawData );
			mpImguiDrawData		= pPendingDrawData;
			mLastDrawFrameIndex	= mpImguiDrawData->mFrameIndex;
		}
	}

	return mpImguiDrawData;
}

//=================================================================================================
// Convert the Vertices of a draw group from network command to Dear Imgui Format
// Note: A template, to not test if colors need converting for every vertex
//=================================================================================================
template<bool bConvertColor>
static void CopyVertices(const Client& client, const NetImgui::Internal::ImguiDrawGroup& drawGroup, ImDrawVert* pVertexDst)
{
	constexpr float kUVRangeMin		= static_cast<float>(NetImgui::Internal::ImguiVert::kUvRange_Min);
	constexpr float kUVRangeMax		= static_cast<float>(NetImgui::Internal::ImguiVert::kUvRange_Max);

	const NetImgui::Internal::ImguiVert* pVertexSrc = drawGroup.mpVertices.Get();
	for (uint32_t vtxIdx(0); vtxIdx < drawGroup.mVerticeCount; ++vtxIdx)
	{
		pVertexDst[vtxIdx].pos.x	= pVertexSrc[vtxIdx].mPos[0] + drawGroup.mReferenceCoord[0];
		pVertexDst[vtxIdx].pos.y	= pVertexSrc[vtxIdx].mPos[1] + drawGroup.mReferenceCoord[1];
		pVertexDst[vtxIdx].uv.x		= (static_cast<float>(pVertexSrc[vtxIdx].mUV[0]) * (kUVRangeMax - kUVRangeMin)) / static_cast<float>(0xFFFF) + kUVRangeMin;
		pVertexDst[vtxIdx].uv.y		= (static_cast<float>(pVertexSrc[vtxIdx].mUV[1]) * (kUVRangeMax - kUVRangeMin)) / static_cast<float>(0xFFFF) + kUVRangeMin;
		pVertexDst[vtxIdx].col		= bConvertColor ? client.ConvertColor(pVertexSrc[vtxIdx].mColor) : pVertexSrc[vtxIdx].mColor;
	}
}

//=================================================================================================
// Create a new Dear Imgui DrawData ready to be submitted for rendering
//=================================================================================================
void Client::ProcessCmdDrawFrame(NetImgui::Internal::CmdDrawFrame* pCmdDrawFrame)
{
	if (!pCmdDrawFrame){
		return;
	}
	// Main thread can use 'mMouseCursor' at any time, never assign it an invalid value
	const ImGuiMouseCursor cursor	= static_cast<ImGuiMouseCursor>(pCmdDrawFrame->mMouseCursor);
	mMouseCursor					= cursor >= ImGuiMouseCursor_None && cursor < ImGuiMouseCursor_COUNT ? cursor : ImGuiMouseCursor_Arrow;

	NetImguiImDrawData* pDrawData	= NetImgui::Internal::netImguiNew<NetImguiImDrawData>();
	pDrawData->mFrameIndex			= pCmdDrawFrame->mFrameIndex;
	pDrawData->Valid				= true;
	pDrawData->TotalVtxCount		= static_cast<int>(pCmdDrawFrame->mTotalVerticeCount);
	pDrawData->TotalIdxCount		= static_cast<int>(pCmdDrawFrame->mTotalIndiceCount);
	pDrawData->DisplayPos.x			= pCmdDrawFrame->mDisplayArea[0];
	pDrawData->DisplayPos.y			= pCmdDrawFrame->mDisplayArea[1];
	pDrawData->DisplaySize.x		= pCmdDrawFrame->mDisplayArea[2] - pCmdDrawFrame->mDisplayArea[0];
	pDrawData->DisplaySize.y		= pCmdDrawFrame->mDisplayArea[3] - pCmdDrawFrame->mDisplayArea[1];
	pDrawData->FramebufferScale		= ImVec2(1,1); //! @sammyfreg Currently untested, so force set to 1
	pDrawData->OwnerViewport		= nullptr;

	ImDrawList* pCmdList			= pDrawData->CmdLists[0];
	pCmdList->IdxBuffer.resize(pCmdDrawFrame->mTotalIndiceCount);
	pCmdList->VtxBuffer.resize(pCmdDrawFrame->mTotalVerticeCount);
	pCmdList->CmdBuffer.resize(pCmdDrawFrame->mTotalDrawCount);
	pCmdList->Flags					= ImDrawListFlags_AllowVtxOffset|ImDrawListFlags_AntiAliasedLines|ImDrawListFlags_AntiAliasedFill|ImDrawListFlags_AntiAliasedLinesUseTex;

	if( pCmdDrawFrame->mTotalDrawCount != 0 )
	{
		uint32_t indexOffset(0), vertexOffset(0);
		ImDrawIdx* pIndexDst			= pCmdList->IdxBuffer.Data; // Can be null, when no draw has any content
		ImDrawVert* pVertexDst			= pCmdList->VtxBuffer.Data;
		ImDrawCmd* pCommandDst			= pCmdList->CmdBuffer.Data;

		for(uint32_t i(0); i<pCmdDrawFrame->mDrawGroupCount; ++i){
			const NetImgui::Internal::ImguiDrawGroup& drawGroup = pCmdDrawFrame->mpDrawGroups[i];

			// Copy/Convert Indices from network command to Dear ImGui indices format
			const uint16_t* pIndices = reinterpret_cast<const uint16_t*>(drawGroup.mpIndices.Get());
			if (drawGroup.mBytePerIndex == sizeof(ImDrawIdx))
			{
				memcpy(pIndexDst, pIndices, drawGroup.mIndiceCount*sizeof(ImDrawIdx));
			}
			else
			{
				for (uint32_t indexIdx(0); indexIdx < drawGroup.mIndiceCount; ++indexIdx){
					pIndexDst[indexIdx] = static_cast<ImDrawIdx>(pIndices[indexIdx]);
				}
			}

			// Convert the Vertices
			if( mRGBA32_A_Mask == 0 ){
				CopyVertices<false>(*this, drawGroup, pVertexDst);
			}
			else{
				CopyVertices<true>(*this, drawGroup, pVertexDst);
			}

			// Convert the Draws from network command to Dear Imgui Format
			const NetImgui::Internal::ImguiDraw* pDrawSrc = drawGroup.mpDraws.Get();
			for(uint32_t drawIdx(0); drawIdx<drawGroup.mDrawCount; ++drawIdx)
			{
				pCommandDst[drawIdx].ClipRect.x			= pDrawSrc[drawIdx].mClipRect[0];
				pCommandDst[drawIdx].ClipRect.y			= pDrawSrc[drawIdx].mClipRect[1];
				pCommandDst[drawIdx].ClipRect.z			= pDrawSrc[drawIdx].mClipRect[2];
				pCommandDst[drawIdx].ClipRect.w			= pDrawSrc[drawIdx].mClipRect[3];
				pCommandDst[drawIdx].VtxOffset			= pDrawSrc[drawIdx].mVtxOffset + vertexOffset;
				pCommandDst[drawIdx].IdxOffset			= pDrawSrc[drawIdx].mIdxOffset + indexOffset;
				pCommandDst[drawIdx].ElemCount			= pDrawSrc[drawIdx].mIdxCount;
				pCommandDst[drawIdx].UserCallback		= nullptr;
				pCommandDst[drawIdx].UserCallbackData	= nullptr;
				pCommandDst[drawIdx].TexRef._TexID		= NetImgui::Internal::ConvertFromClientTexID(pDrawSrc[drawIdx].mClientTexId);
			}

			pIndexDst		+= drawGroup.mIndiceCount;
			pVertexDst		+= drawGroup.mVerticeCount;
			pCommandDst		+= drawGroup.mDrawCount;
			indexOffset		+= drawGroup.mIndiceCount;
			vertexOffset	+= drawGroup.mVerticeCount;
		}
	}
	mpFrameDrawPrev	= pCmdDrawFrame;
	mPendingImguiDrawDataIn.Assign(pDrawData);
}

//=================================================================================================
// Note: Caller must take ownership of item and delete the object
//=================================================================================================
NetImgui::Internal::CmdInput* Client::TakePendingInput()
{
	return mPendingInputOut.Release();
}

NetImgui::Internal::CmdClipboard* Client::TakePendingClipboard()
{
	return mPendingClipboardOut.Release();
}

//=================================================================================================
// Capture current received Dear ImGui input, and forward it to the active client
// Note:	Even if a client is not focused, we are still sending it the mouse position,
//			so it can update its UI.
// Note:	Sending an input command, will trigger a redraw on the client,
//			which we receive on the server afterward
//=================================================================================================
void Client::CaptureImguiInput()
{
	// Capture input from Dear ImGui (when this Client is in focus)
	const ImGuiIO& io = ImGui::GetIO();
	if( mbIsVisible ){
		if( ImGui::IsWindowFocused() ){
			const size_t initialSize	= mPendingInputChars.size();
			const size_t addedChar		= io.InputQueueCharacters.size();
			if( addedChar ){
				mPendingInputChars.resize(initialSize+addedChar);
				memcpy(&mPendingInputChars[initialSize], io.InputQueueCharacters.Data, addedChar*sizeof(ImWchar));
			}

			mMouseWheelPos[0] += io.MouseWheel;
			mMouseWheelPos[1] += io.MouseWheelH;
		}

		// Update persistent mouse status
		if( ImGui::IsMousePosValid(&io.MousePos)){
			mMousePos[0] = io.MousePos.x - ImGui::GetCursorScreenPos().x;
			mMousePos[1] = io.MousePos.y - ImGui::GetCursorScreenPos().y;
		}
	}

	// This method is tied to the Server VSync setting, which might not match our client desired refresh setting
	// When client refresh drops too much, take into consideration the lenght of the Server frame, to evaluate if we should update or not
	bool wasActive		= mbIsActive;
	mbIsActive			= ImGui::IsWindowFocused();
	float clientFPS		= !mbIsVisible	? 0.f
						: !mbIsActive	? NetImguiServer::Config::Server::sRefreshFPSInactive
										: NetImguiServer::Config::Server::sRefreshFPSActive;
	float elapsedMs		= static_cast<float>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - mLastUpdateTime).count()) / 1000.f;
	bool bRefresh		= (wasActive != mbIsActive)	|| elapsedMs > 1000.f/60.f;

	if( !bRefresh ){
		return;
	}

	// Try to re-acquire unsent input command, or create a new one if none pending
	NetImgui::Internal::CmdInput* pNewInput = TakePendingInput();
	pNewInput								= pNewInput ? pNewInput : NetImgui::Internal::netImguiNew<NetImgui::Internal::CmdInput>();

	// Create new Input command to send to client
	NetImguiServer::Config::Client config;
	NetImguiServer::Config::Client::GetConfigByID(mClientConfigID, config);
	pNewInput->mScreenSize[0]		= static_cast<uint16_t>(ImGui::GetContentRegionAvail().x);
	pNewInput->mScreenSize[1]		= static_cast<uint16_t>(ImGui::GetContentRegionAvail().y);
	pNewInput->mMousePos[0]			= static_cast<int16_t>(mMousePos[0]);
	pNewInput->mMousePos[1]			= static_cast<int16_t>(mMousePos[1]);
	pNewInput->mMouseWheelVert		= mMouseWheelPos[0];
	pNewInput->mMouseWheelHoriz		= mMouseWheelPos[1];
	pNewInput->mCompressionUse		= NetImguiServer::Config::Server::sCompressionEnable;
	pNewInput->mCompressionSkip		= mbCompressionSkipOncePending;
	pNewInput->mFontDPIScaling		= 1.f;
	pNewInput->mDesiredFps			= clientFPS;

	if( config.mDPIScaleEnabled )
	{
		float scale					= ImGui::GetMainViewport()->DpiScale;
		scale						= scale > 1.f ? scale : 1.f;
		pNewInput->mFontDPIScaling	= 1.f + (scale - 1.f) * NetImguiServer::Config::Server::sDPIScaleRatio;
	}

	mbCompressionSkipOncePending	= false;

	if( (mbIsVisible && mbIsActive) && ImGui::IsWindowFocused() )
	{
		// Mouse Buttons Inputs
		// If Dear ImGui Update this enum, must also adjust our enum copy
		static_assert(	static_cast<int>(NetImgui::Internal::CmdInput::NetImguiMouseButton::ImGuiMouseButton_COUNT) ==
						static_cast<int>(ImGuiMouseButton_::ImGuiMouseButton_COUNT), "Update the NetImgui enum to match the updated Dear ImGui enum");
		pNewInput->mMouseDownMask = 0;
		pNewInput->mMouseDownMask |= ImGui::IsMouseDown(ImGuiMouseButton_::ImGuiMouseButton_Left)	? 1<<NetImgui::Internal::CmdInput::ImGuiMouseButton_Left : 0;
		pNewInput->mMouseDownMask |= ImGui::IsMouseDown(ImGuiMouseButton_::ImGuiMouseButton_Right)	? 1<<NetImgui::Internal::CmdInput::ImGuiMouseButton_Right : 0;
		pNewInput->mMouseDownMask |= ImGui::IsMouseDown(ImGuiMouseButton_::ImGuiMouseButton_Middle)	? 1<<NetImgui::Internal::CmdInput::ImGuiMouseButton_Middle : 0;
		pNewInput->mMouseDownMask |= ImGui::IsMouseDown(3)											? 1<<NetImgui::Internal::CmdInput::ImGuiMouseButton_Extra1 : 0;
		pNewInput->mMouseDownMask |= ImGui::IsMouseDown(4)											? 1<<NetImgui::Internal::CmdInput::ImGuiMouseButton_Extra2 : 0;

		// Keyboard / Gamepads Inputs
		// If Dear ImGui Update their enum, must also adjust our enum copy,
		// so adding a few check to detect a change
		#define EnumKeynameTest(KEYNAME) static_cast<int>(NetImgui::Internal::CmdInput::NetImguiKeys::KEYNAME) == static_cast<int>(ImGuiKey::KEYNAME-ImGuiKey::ImGuiKey_NamedKey_BEGIN), "Update the NetImgui enum to match the updated Dear ImGui enum"
		static_assert(NetImgui::Internal::CmdInput::NetImguiKeys::ImGuiKey_COUNT == (ImGuiKey_NamedKey_END-ImGuiKey_NamedKey_BEGIN), "Update the NetImgui enum to match the updated Dear ImGui enum");
		static_assert(EnumKeynameTest(ImGuiKey_Tab));
		static_assert(EnumKeynameTest(ImGuiKey_Escape));
		static_assert(EnumKeynameTest(ImGuiKey_RightSuper));
		static_assert(EnumKeynameTest(ImGuiKey_Apostrophe));
		static_assert(EnumKeynameTest(ImGuiKey_Keypad0));
		static_assert(EnumKeynameTest(ImGuiKey_CapsLock));
		static_assert(EnumKeynameTest(ImGuiKey_GamepadStart));
		static_assert(EnumKeynameTest(ImGuiKey_GamepadLStickUp));
		static_assert(EnumKeynameTest(ImGuiKey_ReservedForModCtrl));
		static_assert(EnumKeynameTest(ImGuiKey_ReservedForModShift));
		static_assert(EnumKeynameTest(ImGuiKey_ReservedForModAlt));
		static_assert(EnumKeynameTest(ImGuiKey_ReservedForModSuper));
		static_assert(EnumKeynameTest(ImGuiKey_GamepadStart));
		static_assert(EnumKeynameTest(ImGuiKey_GamepadR3));
		static_assert(EnumKeynameTest(ImGuiKey_GamepadLStickUp));
		static_assert(EnumKeynameTest(ImGuiKey_GamepadRStickRight));

		// Save every keydown status to out bitmask
		uint64_t valueMask(0);
		for (uint32_t i(0); i < ImGuiKey::ImGuiKey_NamedKey_COUNT; ++i) {
			valueMask |= ImGui::IsKeyDown(static_cast<ImGuiKey>(ImGuiKey_NamedKey_BEGIN+i)) ? 0x0000000000000001ull << (i%64) : 0;
			if( ((i % 64) == 63) || i == (ImGuiKey::ImGuiKey_NamedKey_COUNT-1)){
				pNewInput->mInputDownMask[i/64] = valueMask;
				valueMask						= 0;
			}
		}
		// Save analog keys (gamepad)
		for (uint32_t i(0); i < NetImgui::Internal::CmdInput::kAnalog_Count; ++i) {
			pNewInput->mInputAnalog[i] = ImGui::GetIO().KeysData[NetImgui::Internal::CmdInput::kAnalog_First+i].AnalogValue;
		}
		// Gamepad only forwarded while the Server uses it (the Server App can turn it off while unfocused)
		if ((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) == 0) {
			for (uint32_t i(ImGuiKey_GamepadStart-ImGuiKey_NamedKey_BEGIN); i <= ImGuiKey_GamepadRStickDown-ImGuiKey_NamedKey_BEGIN; ++i) {
				pNewInput->mInputDownMask[i/64] &= ~(0x0000000000000001ull << (i%64));
			}
			for (uint32_t i(0); i < NetImgui::Internal::CmdInput::kAnalog_Count; ++i) {
				pNewInput->mInputAnalog[i] = 0.f;
			}
		}
	}

	// Copy waiting characters inputs
	static_assert(sizeof(pNewInput->mKeyChars[0]) == sizeof(ImWchar), "Update CmdInput::mKeyChars to match the Dear ImGui character size");
	size_t addedKeyCount = std::min<size_t>(NetImgui::Internal::ArrayCount(pNewInput->mKeyChars)-pNewInput->mKeyCharCount, mPendingInputChars.size());
	if( addedKeyCount ){
		memcpy(&pNewInput->mKeyChars[pNewInput->mKeyCharCount], &mPendingInputChars[0], addedKeyCount*sizeof(ImWchar));
		pNewInput->mKeyCharCount	+= static_cast<uint16_t>(addedKeyCount);
		mPendingInputChars.erase(mPendingInputChars.begin(), mPendingInputChars.begin()+addedKeyCount);
	}

	mPendingInputOut.Assign(pNewInput);
	mLastUpdateTime = std::chrono::steady_clock::now();
}

}} // namespace NetImguiServer { namespace RemoteClient
