#pragma once

//=================================================================================================
// FAKE SERVER
//-------------------------------------------------------------------------------------------------
// Minimal stand-in for the NetImgui Server, talking to the real client code over loopback.
// It has no thread of its own: the test calls 'Update()' (or a method waiting on something),
// so the test always controls when the server answers, or stays silent.
//
// Must be included after 'NetImgui_Api.h' with 'NETIMGUI_IMPLEMENTATION' defined, since it relies
// on NetImgui internals (commands and network code).
//=================================================================================================
#include "../Common/FakePeer.h"

namespace NetImguiTest
{

//=================================================================================================
class FakeServer : public FakePeer
//=================================================================================================
{
public:
	struct Texture
	{
		Internal::ClientTextureID		mID		= 0;
		Internal::CmdTexture::eType		mStatus	= Internal::CmdTexture::eType::Create;
		uint16_t						mWidth	= 0;
		uint16_t						mHeight	= 0;
		std::vector<uint8_t>			mPixels;
	};

	FakeServer()
	{
		Internal::StringCopy(mVersion.mClientName, "FakeServer");
	}

	~FakeServer()
	{
		CloseClient();
	}

	//---------------------------------------------------------------------------------------------
	// Exchange the 'Version' command with the client ('mVersion' can be modified before this)
	//---------------------------------------------------------------------------------------------
	bool Handshake()
	{
		mClientVersion = Internal::CmdVersion();
		return Send(mVersion) && Receive(mClientVersion);
	}

	// Client reaching us
	bool AcceptAndHandshake()
	{
		CloseClient();
		return Accept() && Handshake();
	}

	// Reach a client waiting for a connection
	bool Connect(uint32_t port, const char* host = "127.0.0.1")
	{
		CloseClient();
		mpSocket = Network::Connect(host, port);
		return mpSocket && Handshake();
	}

	bool SendClipboard(const char* text)
	{
		Internal::CmdClipboard* pCmdClipboard = Internal::CmdClipboard::Create(text);
		pCmdClipboard->ToOffsets();
		const bool bSuccess = Send(*pCmdClipboard);
		Internal::netImguiDelete(pCmdClipboard);
		return bSuccess;
	}

	void CloseClient()
	{
		Internal::netImguiDeleteSafe(mpFrame);
		CloseConnection();
	}

	//---------------------------------------------------------------------------------------------
	// Last texture command received for this ID
	//---------------------------------------------------------------------------------------------
	const Texture* FindTexture(Internal::ClientTextureID textureID)const
	{
		for(size_t i(mTextures.size()); i>0; --i){
			if( mTextures[i-1].mID == textureID ){
				return &mTextures[i-1];
			}
		}
		return nullptr;
	}

	//---------------------------------------------------------------------------------------------
	// Copy of everything drawn by the last frame, to compare frames with each other.
	// Leaves out padding (never initialized by client) and anything unrelated to the display.
	//---------------------------------------------------------------------------------------------
	std::vector<uint8_t> GetFrameContent()const
	{
		std::vector<uint8_t> content;
		auto addData = [&content](const void* pData, size_t size){
			const uint8_t* pBytes = reinterpret_cast<const uint8_t*>(pData);
			content.insert(content.end(), pBytes, pBytes + size);
		};

		for(uint32_t i(0); mpFrame && i<mpFrame->mDrawGroupCount; ++i)
		{
			const Internal::ImguiDrawGroup& group = mpFrame->mpDrawGroups[i];
			addData(group.mReferenceCoord,	group.mVerticeCount > 0 ? sizeof(group.mReferenceCoord) : 0);
			addData(group.mpIndices.Get(),	static_cast<size_t>(group.mIndiceCount) * group.mBytePerIndex);
			addData(group.mpVertices.Get(),	group.mVerticeCount * sizeof(Internal::ImguiVert));
			for(uint32_t j(0); j<group.mDrawCount; ++j){
				addData(&group.mpDraws[j], offsetof(Internal::ImguiDraw, PADDING));
			}
		}
		return content;
	}

	Internal::CmdVersion		mVersion;						// Sent to client during the handshake
	Internal::CmdVersion		mClientVersion;					// Received during the handshake
	std::string					mClientRename;					// Last name received after the handshake
	std::string					mClipboard;						// Last clipboard content received
	Internal::CmdBackground		mBackground;					// Last background settings received
	uint32_t					mBackgroundCount	= 0;		// Number of background settings received
	uint32_t					mFileCount			= 0;		// Number of files received
	std::vector<Texture>		mTextures;					// Every texture commands received, oldest first
	Internal::CmdDrawFrame*		mpFrame				= nullptr;	// Last frame received (uncompressed)
	uint32_t					mFrameCount			= 0;		// Number of frames received
	uint32_t					mFrameCountPacked	= 0;		// Number of frames received that were compressed
	uint32_t					mFrameCountInvalid	= 0;		// Number of compressed frames received without having the frame they are based on

private:
	void ProcessCommand(Internal::CmdHeader* pCommand) override
	{
		switch( pCommand->mType )
		{
		case Internal::CmdHeader::eCommands::DrawFrame:
			ProcessFrame(static_cast<Internal::CmdDrawFrame*>(pCommand));
			return; // Took ownership of the command
		case Internal::CmdHeader::eCommands::Texture:
		{
			auto pCmdTexture		= static_cast<Internal::CmdTexture*>(pCommand);
			const uint8_t* pPixels	= pCmdTexture->mpTextureData.ToPointer();
			Texture texture;
			texture.mID				= pCmdTexture->mTextureClientID;
			texture.mStatus			= pCmdTexture->mStatus;
			texture.mWidth			= pCmdTexture->mWidth;
			texture.mHeight			= pCmdTexture->mHeight;
			texture.mPixels.assign(pPixels, pPixels + (pCmdTexture->mSize - sizeof(Internal::CmdTexture)));
			mTextures.push_back(texture);
			break;
		}
		case Internal::CmdHeader::eCommands::ClientName:
			mClientRename = static_cast<Internal::CmdClientName*>(pCommand)->mClientName;
			break;
		case Internal::CmdHeader::eCommands::Background:
			mBackground = *static_cast<Internal::CmdBackground*>(pCommand);
			mBackgroundCount++;
			break;
		case Internal::CmdHeader::eCommands::Clipboard:
			static_cast<Internal::CmdClipboard*>(pCommand)->ToPointers();
			mClipboard = static_cast<Internal::CmdClipboard*>(pCommand)->mContentUTF8.Get();
			break;
		case Internal::CmdHeader::eCommands::SendFile:
			mFileCount++;
			break;
		case Internal::CmdHeader::eCommands::Version:
		case Internal::CmdHeader::eCommands::Input:
		case Internal::CmdHeader::eCommands::Count:
			break;
		}
		Internal::netImguiDelete(pCommand);
	}

	// Same handling as 'Client::ReceiveDrawFrame' on the real server
	void ProcessFrame(Internal::CmdDrawFrame* pFrame)
	{
		pFrame->ToPointers();
		mFrameCount++;
		if( pFrame->mCompressed )
		{
			Internal::CmdDrawFrame* pFrameUnpacked = nullptr;
			mFrameCountPacked++;
			if( mpFrame && mpFrame->mFrameIndex+1 == pFrame->mFrameIndex ){
				pFrameUnpacked = Internal::DecompressCmdDrawFrame(mpFrame, pFrame);
			}
			else{
				mFrameCountInvalid++;
			}
			Internal::netImguiDelete(pFrame);
			pFrame = pFrameUnpacked;
		}
		Internal::netImguiDelete(mpFrame);
		mpFrame = pFrame;
	}
};

} // namespace NetImguiTest
