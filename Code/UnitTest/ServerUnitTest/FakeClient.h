#pragma once

//=================================================================================================
// FAKE CLIENT
//-------------------------------------------------------------------------------------------------
// Minimal stand-in for a program using NetImgui, talking to the real server code over loopback.
//=================================================================================================
#include "../Common/FakePeer.h"
#include <vector>

namespace NetImguiTest
{

//=================================================================================================
class FakeClient : public FakePeer
//=================================================================================================
{
public:
	FakeClient()
	{
		Internal::StringCopy(mVersion.mClientName, "FakeClient");
	}

	~FakeClient()
	{
		Internal::netImguiDeleteSafe(mpFramePrev);
	}

	//---------------------------------------------------------------------------------------------
	// Open a connection, without answering the server
	//---------------------------------------------------------------------------------------------
	bool ConnectSilent(uint32_t port, const char* host = "127.0.0.1")
	{
		CloseConnection();
		mpSocket = Network::Connect(host, port);
		return mpSocket != nullptr;
	}

	//---------------------------------------------------------------------------------------------
	// Exchange the 'Version' command with the server ('mVersion' can be modified before this)
	//---------------------------------------------------------------------------------------------
	bool Handshake(int timeoutMs = 5000)
	{
		mServerVersion = Internal::CmdVersion();
		return Receive(mServerVersion, timeoutMs) && Send(mVersion);
	}

	bool Connect(uint32_t port, const char* host = "127.0.0.1")
	{
		return ConnectSilent(port, host) && Handshake();
	}

	// Server reaching us
	bool AcceptAndHandshake(int timeoutMs = 5000)
	{
		return Accept(timeoutMs) && Handshake();
	}

	//---------------------------------------------------------------------------------------------
	// Send a frame with a single triangle
	//---------------------------------------------------------------------------------------------
	bool SendFrame(uint32_t color, uint64_t textureID = 0, bool bCompressed = false)
	{
		ImDrawList drawList(nullptr);
		for(ImDrawIdx i(0); i<3; ++i)
		{
			ImDrawVert vertex;
			vertex.pos	= ImVec2(10.f + 20.f*static_cast<float>(i), 30.f);
			vertex.uv	= ImVec2(0.f, 0.f);
			vertex.col	= color;
			drawList.VtxBuffer.push_back(vertex);
			drawList.IdxBuffer.push_back(i);
		}
		ImDrawCmd drawCmd;
		drawCmd.ClipRect	= ImVec4(0.f, 0.f, 200.f, 100.f);
		drawCmd.TexRef		= ImTextureRef(static_cast<ImTextureID>(textureID));
		drawCmd.ElemCount	= 3;
		drawList.CmdBuffer.push_back(drawCmd);
		drawList._OwnerName	= "FakeWindow";

		ImDrawData drawData;
		drawData.Valid			= true;
		drawData.DisplaySize	= ImVec2(200.f, 100.f);
		drawData.CmdLists.push_back(&drawList);
		drawData.CmdListsCount	= 1;
		drawData.TotalVtxCount	= 3;
		drawData.TotalIdxCount	= 3;

		Internal::CmdDrawFrame* pFrame	= Internal::ConvertToCmdDrawFrame(&drawData, ImGuiMouseCursor_Arrow);
		pFrame->mFrameIndex				= mFrameIndex++;
		bool bSuccess					= false;
		if( bCompressed && mpFramePrev )
		{
			Internal::CmdDrawFrame* pFramePacked = Internal::CompressCmdDrawFrame(mpFramePrev, pFrame);
			pFramePacked->ToOffsets();
			if( mpFrameModify ){
				mpFrameModify(*pFramePacked);
			}
			bSuccess = Send(*pFramePacked);
			Internal::netImguiDelete(pFramePacked);
		}
		else if( !bCompressed )
		{
			pFrame->ToOffsets();
			if( mpFrameModify ){
				mpFrameModify(*pFrame);
			}
			bSuccess = Send(*pFrame);
			pFrame->ToPointers();
		}
		Internal::netImguiDelete(mpFramePrev);
		mpFramePrev = pFrame;
		return bSuccess;
	}

	//---------------------------------------------------------------------------------------------
	// Send a RGBA texture (or part of it) filled with 1 color
	//---------------------------------------------------------------------------------------------
	// With the Alpha8 format, 'color' is the alpha value of every pixels
	// The texture is square, unless a height is specified
	bool SendTexture(uint64_t textureID, Internal::CmdTexture::eType type, uint32_t color, uint16_t size, uint16_t offset = 0, NetImgui::eTexFormat format = NetImgui::eTexFormat::kTexFmtRGBA8, uint16_t height = 0)
	{
		const bool isAlpha8					= format == NetImgui::eTexFormat::kTexFmtA8;
		height								= height ? height : size;
		const uint32_t pixelCount			= static_cast<uint32_t>(size) * height;
		const uint32_t dataSize				= pixelCount * (isAlpha8 ? sizeof(uint8_t) : sizeof(uint32_t));
		Internal::CmdTexture* pCmdTexture	= Internal::netImguiSizedNew<Internal::CmdTexture>(sizeof(Internal::CmdTexture) + dataSize);
		uint8_t* pPixels					= reinterpret_cast<uint8_t*>(&pCmdTexture[1]);
		for(uint32_t i(0); i<pixelCount; ++i){
			if( isAlpha8 ){
				pPixels[i] = static_cast<uint8_t>(color);
			}
			else{
				reinterpret_cast<uint32_t*>(pPixels)[i] = color;
			}
		}
		pCmdTexture->mSize				= static_cast<uint32_t>(sizeof(Internal::CmdTexture)) + dataSize;
		pCmdTexture->mTextureClientID	= textureID;
		pCmdTexture->mStatus			= type;
		pCmdTexture->mFormat			= type == Internal::CmdTexture::eType::Destroy ? static_cast<uint8_t>(NetImgui::eTexFormat::kTexFmt_Invalid) : static_cast<uint8_t>(format);
		pCmdTexture->mUpdatable			= true;
		pCmdTexture->mWidth				= size;
		pCmdTexture->mHeight			= height;
		pCmdTexture->mOffsetX			= offset;
		pCmdTexture->mOffsetY			= offset;
		pCmdTexture->mpTextureData.SetPtr(pPixels);
		pCmdTexture->mpTextureData.ToOffset();
		const bool bSuccess				= Send(*pCmdTexture);
		Internal::netImguiDelete(pCmdTexture);
		return bSuccess;
	}

	bool SendName(const char* name)
	{
		Internal::CmdClientName cmdName;
		Internal::StringCopy(cmdName.mClientName, name);
		return Send(cmdName);
	}

	bool SendClipboard(const char* text)
	{
		Internal::CmdClipboard* pCmdClipboard = Internal::CmdClipboard::Create(text);
		pCmdClipboard->ToOffsets();
		const bool bSuccess = Send(*pCmdClipboard);
		Internal::netImguiDelete(pCmdClipboard);
		return bSuccess;
	}

	bool SendFile(const char* filename, const char* folder, const std::string& content)
	{
		Internal::CmdSendFile* pCmdSendFile = Internal::CmdSendFile::Create(filename, folder, content.data(), content.size());
		pCmdSendFile->ToOffsets();
		const bool bSuccess = Send(*pCmdSendFile);
		Internal::netImguiDelete(pCmdSendFile);
		return bSuccess;
	}

	bool SendBackground(const ImVec4& color, const ImVec4& tint, uint64_t textureID)
	{
		Internal::CmdBackground cmdBackground;
		memcpy(cmdBackground.mClearColor, &color, sizeof(cmdBackground.mClearColor));
		memcpy(cmdBackground.mTextureTint, &tint, sizeof(cmdBackground.mTextureTint));
		cmdBackground.mTextureId = textureID;
		return Send(cmdBackground);
	}

	Internal::CmdVersion	mVersion;							// Sent to server during the handshake
	Internal::CmdVersion	mServerVersion;						// Received during the handshake
	Internal::CmdInput		mInput;								// Last input received
	uint32_t				mInputCount				= 0;		// Number of inputs received
	uint32_t				mInputCountSkip			= 0;		// Number of inputs received that asked for an uncompressed frame
	std::vector<uint16_t>	mInputText;							// Every characters received
	std::string				mClipboard;							// Last clipboard content received
	std::string				mClipboardAtPaste;					// Clipboard content when receiving the 'V' key
	bool					mbClipboardAtPaste		= false;	// If the 'V' key was received (reset both before each use)
	uint64_t				mFrameIndex				= 0;		// Index given to the next frame
	void					(*mpFrameModify)(Internal::CmdDrawFrame&) = nullptr; // Corrupts the frames right before they are sent (still using offsets)

private:
	void ProcessCommand(Internal::CmdHeader* pCommand) override
	{
		if( pCommand->mType == Internal::CmdHeader::eCommands::Input )
		{
			mInput			= *static_cast<Internal::CmdInput*>(pCommand);
			mInputCount		+= 1;
			mInputCountSkip	+= mInput.mCompressionSkip ? 1 : 0;
			if( !mbClipboardAtPaste && mInput.IsKeyDown(Internal::CmdInput::ImGuiKey_V) ){
				mbClipboardAtPaste	= true;
				mClipboardAtPaste	= mClipboard;
			}
			mInputText.insert(mInputText.end(), mInput.mKeyChars, mInput.mKeyChars + mInput.mKeyCharCount);
		}
		else if( pCommand->mType == Internal::CmdHeader::eCommands::Clipboard )
		{
			static_cast<Internal::CmdClipboard*>(pCommand)->ToPointers();
			mClipboard = static_cast<Internal::CmdClipboard*>(pCommand)->mContentUTF8.Get();
		}
		Internal::netImguiDelete(pCommand);
	}

	Internal::CmdDrawFrame*	mpFramePrev				= nullptr;	// Last frame sent, used as base for the compression
};

} // namespace NetImguiTest
