#include "NetImgui_CmdPackets.h"

namespace NetImgui { namespace Internal
{

void CmdDrawFrame::ToPointers()
{
	if( !mpDrawGroups.IsPointer() )
	{
		mpDrawGroups.ToPointer();
		for (uint32_t i(0); i < mDrawGroupCount; ++i) {
			mpDrawGroups[i].ToPointers();
		}
	}
}

void CmdDrawFrame::ToOffsets()
{
	if( !mpDrawGroups.IsOffset() )
	{
		for (uint32_t i(0); i < mDrawGroupCount; ++i) {
			mpDrawGroups[i].ToOffsets();
		}
		mpDrawGroups.ToOffset();
	}
}

void ImguiDrawGroup::ToPointers()
{
	if( !mpIndices.IsPointer() ) //Safer to test the first element after CmdHeader
	{
		mpIndices.ToPointer();
		mpVertices.ToPointer();
		mpDraws.ToPointer();
	}
}

void ImguiDrawGroup::ToOffsets()
{
	if( !mpIndices.IsOffset() ) //Safer to test the first element after CmdHeader
	{
		mpIndices.ToOffset();
		mpVertices.ToOffset();
		mpDraws.ToOffset();
	}
}

bool CmdInput::IsKeyDown(CmdInput::NetImguiKeys netimguiKey) const
{
	uint32_t valIndex	= netimguiKey/64;
	uint64_t valMask	= 0x0000000000000001ull << (netimguiKey%64);
	return mInputDownMask[valIndex] & valMask;
}

bool CmdBackground::operator==(const CmdBackground& cmp)const
{
	bool sameValue(true);
	for(size_t i(0); i<sizeof(CmdBackground)/8; i++){
		sameValue &= reinterpret_cast<const uint64_t*>(this)[i] == reinterpret_cast<const uint64_t*>(&cmp)[i];
	}
	return sameValue;
}

bool CmdBackground::operator!=(const CmdBackground& cmp)const
{
	return (*this == cmp) == false;
}

void CmdClipboard::ToPointers()
{
	if( !mContentUTF8.IsPointer() ){
		mContentUTF8.ToPointer();
	}
}

void CmdClipboard::ToOffsets()
{
	if( !mContentUTF8.IsOffset() ){
		mContentUTF8.ToOffset();
	}
}

CmdClipboard* CmdClipboard::Create(const char* clipboard)
{
	if( clipboard )
	{
		size_t clipboardByteSize(0);
		while(clipboard[clipboardByteSize++] != 0);
		size_t totalDataCount			= DivUp<size_t>(sizeof(CmdClipboard), ComDataSize) + DivUp<size_t>(clipboardByteSize, ComDataSize);
		auto pNewClipboard				= NetImgui::Internal::netImguiSizedNew<CmdClipboard>(totalDataCount*ComDataSize);
		reinterpret_cast<ComDataType*>(pNewClipboard)[totalDataCount-1] = 0; // Avoid sending uninitialized padding bytes after the text
		pNewClipboard->mSize			= static_cast<uint32_t>(totalDataCount*ComDataSize);
		pNewClipboard->mByteSize		= static_cast<uint64_t>(clipboardByteSize);
		pNewClipboard->mContentUTF8.SetPtr(reinterpret_cast<char*>(&pNewClipboard[1]));
		memcpy(pNewClipboard->mContentUTF8.Get(), clipboard, clipboardByteSize);
		return pNewClipboard;
	}
	return nullptr;
}

void CmdSendFile::ToOffsets()
{
	if( !mpFileData.IsOffset() ){
		mpFileData.ToOffset();
	}
}

CmdSendFile* CmdSendFile::Create(const char* filename, const char* folder, const void* pData, size_t dataSize)
{
	folder = folder ? folder : "";
	if( !filename || filename[0] == 0 || strlen(filename) >= sizeof(mFilename) || strlen(folder) >= sizeof(mFolder) ||
		(!pData && dataSize > 0) || dataSize > kFileSizeLimitMB*kMegabyte )
	{
		return nullptr;
	}

	const size_t totalSize	= static_cast<size_t>(GetCmdSize_SendFile(dataSize));
	auto pNewFile			= netImguiSizedNew<CmdSendFile>(totalSize);
	uint8_t* pFileData		= reinterpret_cast<uint8_t*>(&pNewFile[1]);
	pNewFile->mSize			= static_cast<uint32_t>(totalSize);
	pNewFile->mFileSize		= dataSize;
	pNewFile->mpFileData.SetPtr(pFileData);
	StringCopy(pNewFile->mFilename, filename);
	StringCopy(pNewFile->mFolder, folder);
	if( dataSize > 0 ){
		memcpy(pFileData, pData, dataSize);
	}
	memset(pFileData + dataSize, 0, totalSize - sizeof(CmdSendFile) - dataSize); // Avoid sending uninitialized padding bytes after the data
	return pNewFile;
}

bool IsFileBlocked(const char* filename, const uint8_t* pData, uint64_t dataSize)
{
	// Same types as the ones blocked by Gmail, with a few close variants
	static const char* const kExtensions[] = {
		"ade", "adp", "apk", "appinstaller", "appx", "appxbundle", "bat", "cab", "chm", "cmd", "com", "cpl", "diagcab", "diagcfg", "diagpkg",
		"dll", "dmg", "ex", "ex_", "exe", "hta", "img", "ins", "iso", "isp", "jar", "jnlp", "js", "jse", "lib", "lnk", "mde", "mjs", "msc",
		"msi", "msix", "msixbundle", "msp", "mst", "nsh", "pif", "ps1", "psm1", "reg", "scr", "sct", "shb", "sys", "vb", "vbe", "vbs", "vhd",
		"vhdx", "vxd", "wsc", "wsf", "wsh", "xll"};

	// Find the extension, skipping the characters that Windows ignores at the end ('file.exe. ')
	size_t end = strlen(filename);
	while( end > 0 && (filename[end-1] == '.' || filename[end-1] == ' ') ){
		--end;
	}
	size_t start(end);
	while( start > 0 && filename[start-1] != '.' && filename[start-1] != '/' && filename[start-1] != '\\' ){
		--start;
	}
	char extension[16]	= {};
	const size_t length	= end - start;
	if( start > 0 && filename[start-1] == '.' && length < sizeof(extension) )
	{
		for(size_t i(0); i < length; ++i){
			const char character	= filename[start+i];
			extension[i]			= character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
		}
		for(const char* blocked : kExtensions){
			if( strcmp(extension, blocked) == 0 ){
				return true;
			}
		}
	}

	// Windows program using another extension: starts with 'MZ', and has the position of its 'PE' header at 0x3C
	if( pData && dataSize >= 0x40 && pData[0] == 'M' && pData[1] == 'Z' )
	{
		const uint64_t headerPos =	static_cast<uint64_t>(pData[0x3C])			| (static_cast<uint64_t>(pData[0x3D]) << 8) |
									(static_cast<uint64_t>(pData[0x3E]) << 16)	| (static_cast<uint64_t>(pData[0x3F]) << 24);
		return headerPos + 4 <= dataSize && memcmp(&pData[headerPos], "PE\0\0", 4) == 0;
	}
	return false;
}

bool IsCmdSizeValid(const CmdHeader& header, uint64_t fileSizeMax)
{
	const uint32_t size = header.mSize;
	switch( header.mType )
	{
	case CmdHeader::eCommands::Input:		return size == sizeof(CmdInput);
	case CmdHeader::eCommands::Background:	return size == sizeof(CmdBackground);
	case CmdHeader::eCommands::ClientName:	return size == sizeof(CmdClientName);
	case CmdHeader::eCommands::Texture:		return size >= sizeof(CmdTexture) && size <= kCmdSizeMax_Texture;
	case CmdHeader::eCommands::DrawFrame:	return size >= sizeof(CmdDrawFrame) && size <= kCmdSizeMax_DrawFrame;
	case CmdHeader::eCommands::Clipboard:	return size >= sizeof(CmdClipboard) && size <= kCmdSizeMax_Clipboard;
	case CmdHeader::eCommands::SendFile:	return size >= sizeof(CmdSendFile) && size <= (fileSizeMax > 0 ? GetCmdSize_SendFile(fileSizeMax) : kCmdSizeMax_Ignored);
	case CmdHeader::eCommands::Version:
	case CmdHeader::eCommands::Count:		break;
	}
	return size >= sizeof(CmdHeader) && size <= kCmdSizeMax_Ignored;
}

// Convert an offset to a pointer, only when its data is aligned and entirely inside of the command
// (after its fixed size members). Returns false when it isn't, leaving the offset as is
template <typename TCmd, typename TType>
inline bool ToPointerChecked(const TCmd& cmd, OffsetPointer<TType>& data, uint64_t dataSize)
{
	if( !data.IsOffset() || data.GetOff() > cmd.mSize ){
		return false;
	}
	const uint64_t fieldPos	= static_cast<uint64_t>(reinterpret_cast<const uint8_t*>(&data) - reinterpret_cast<const uint8_t*>(&cmd));
	const uint64_t dataPos	= fieldPos + data.GetOff();
	if( dataPos < sizeof(TCmd) || dataPos > cmd.mSize || dataSize > cmd.mSize - dataPos || dataPos % ComDataSize != 0 ){
		return false;
	}
	data.ToPointer();
	return true;
}

bool CmdClipboard::ToPointersChecked()
{
	// Text must be inside the command and null terminated
	return	mByteSize > 0 &&
			ToPointerChecked(*this, mContentUTF8, mByteSize) &&
			mContentUTF8[static_cast<size_t>(mByteSize-1)] == 0;
}

bool CmdSendFile::ToPointersChecked()
{
	// Entire file must be inside the command, and texts null terminated
	return	mFilename[0] != 0 &&
			memchr(mFilename, 0, sizeof(mFilename)) != nullptr &&
			memchr(mFolder, 0, sizeof(mFolder)) != nullptr &&
			ToPointerChecked(*this, mpFileData, mFileSize);
}

bool CmdTexture::ToPointersChecked()
{
	const uint64_t dataSize = mSize - sizeof(CmdTexture);
	if( mStatus > eType::Destroy || !ToPointerChecked(*this, mpTextureData, dataSize) ){
		return false;
	}
	if( mStatus == eType::Destroy ){
		return true;
	}

	// Custom formats define their own data size
	if( mFormat >= eTexFormat::kTexFmtCustom ){
		return mFormat == eTexFormat::kTexFmtCustom;
	}

	// Data must have the exact size expected from the dimensions. Only an update can be empty.
	// Pixel count is also limited, since the server converts every formats to RGBA
	const uint64_t pixelCount	= static_cast<uint64_t>(mWidth) * mHeight;
	const uint64_t lineSize		= GetTexture_BytePerLine(static_cast<eTexFormat>(mFormat), mWidth);
	return	dataSize == lineSize * mHeight &&
			pixelCount <= kTexturePixelMax &&
			(pixelCount > 0 || mStatus == eType::Update);
}

bool CmdDrawFrame::ToPointersChecked()
{
	const bool bCompressed			= mCompressed != 0;
	const uint64_t uncompressedSize	= bCompressed ? mUncompressedSize : mSize;
	const uint64_t groupsSize		= static_cast<uint64_t>(mDrawGroupCount) * sizeof(ImguiDrawGroup);
	if( uncompressedSize > kCmdSizeMax_DrawFrame || !ToPointerChecked(*this, mpDrawGroups, groupsSize) ){
		return false;
	}

	uint64_t verticeCount(0), indiceCount(0), drawCount(0);
	uint64_t sizeNeeded = sizeof(CmdDrawFrame) + RoundUp<uint64_t>(groupsSize, ComDataSize);
	for(uint32_t i(0); i < mDrawGroupCount; ++i)
	{
		ImguiDrawGroup& group		= mpDrawGroups[i];
		const uint64_t verticeSize	= RoundUp<uint64_t>(static_cast<uint64_t>(group.mVerticeCount) * sizeof(ImguiVert), ComDataSize);
		const uint64_t indiceSize	= RoundUp<uint64_t>(static_cast<uint64_t>(group.mIndiceCount) * group.mBytePerIndex, ComDataSize);
		const uint64_t drawSize		= static_cast<uint64_t>(group.mDrawCount) * sizeof(ImguiDraw);
		// Size of compressed data streams is checked while uncompressing them
		if( (group.mBytePerIndex != 2 && group.mBytePerIndex != 4) ||
			!ToPointerChecked(*this, group.mpIndices,	bCompressed ? 0 : indiceSize) ||
			!ToPointerChecked(*this, group.mpVertices,	bCompressed ? 0 : verticeSize) ||
			!ToPointerChecked(*this, group.mpDraws,		bCompressed ? 0 : drawSize) )
		{
			return false;
		}
		verticeCount	+= group.mVerticeCount;
		indiceCount		+= group.mIndiceCount;
		drawCount		+= group.mDrawCount;
		sizeNeeded		+= verticeSize + indiceSize + drawSize; // Can't overflow, group count is limited by the command size
	}
	return	sizeNeeded		<= uncompressedSize &&
			verticeCount	== mTotalVerticeCount &&
			indiceCount		== mTotalIndiceCount &&
			drawCount		== mTotalDrawCount;
}

// Make sure that draws only use the vertices and indices of their group
bool CmdDrawFrame::IsDrawsValid()const
{
	for(uint32_t i(0); i < mDrawGroupCount; ++i)
	{
		const ImguiDrawGroup& group = mpDrawGroups[i];
		for(uint32_t drawIdx(0); drawIdx < group.mDrawCount; ++drawIdx)
		{
			const ImguiDraw& draw = group.mpDraws[drawIdx];
			if( static_cast<uint64_t>(draw.mIdxOffset) + draw.mIdxCount > group.mIndiceCount || draw.mVtxOffset > group.mVerticeCount ){
				return false;
			}
		}
	}
	return true;
}
}} // namespace NetImgui::Internal
