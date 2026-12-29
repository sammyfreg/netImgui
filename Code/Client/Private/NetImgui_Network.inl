#include "NetImgui_Network.h"

namespace NetImgui { namespace Internal { namespace Network
{

//=================================================================================================
//
//=================================================================================================
void CommandEndPendingCom(PendingCom& pendingCom)
{
	if( pendingCom.bAutoFree ){
		netImguiDeleteSafe(pendingCom.pCommand);
	}
	pendingCom = PendingCom();
}

//=================================================================================================
//
//=================================================================================================
void CommandReceive(SocketInfo* pSocket, PendingCom& pendingRcv, CmdHeader& cmdHeader, uint64_t fileSizeMax)
{
	// Ready to receive new command, starts the process by reading Header
	if( pendingRcv.IsIdle() )
	{
		cmdHeader				= CmdHeader();
		pendingRcv.pCommand		= &cmdHeader;
		pendingRcv.bAutoFree	= false;
	}

	if( pendingRcv.IsPending() )
	{
		DataReceive(pSocket, pendingRcv);

		// Header received, refuse sizes that make no sense before using them
		const bool bHeaderDone = pendingRcv.pCommand == &cmdHeader && pendingRcv.SizeCurrent >= sizeof(CmdHeader);
		if( bHeaderDone && !IsCmdSizeValid(cmdHeader, fileSizeMax) )
		{
			pendingRcv.bError		= true;
		}
		// Detected a new command bigger than header, allocate memory for it
		else if( bHeaderDone && cmdHeader.mSize > sizeof(CmdHeader) )
		{
			CmdHeader* pCmdHeader	= reinterpret_cast<CmdHeader*>(netImguiSizedNew<uint8_t>(cmdHeader.mSize));
			*pCmdHeader				= cmdHeader;
			pendingRcv.pCommand		= pCmdHeader;
			pendingRcv.bAutoFree	= true;
		}
	}
}

//=================================================================================================
//
//=================================================================================================
bool CommandReceiveHandshakeStep(SocketInfo* pSocket, PendingCom& pendingRcv, const std::chrono::steady_clock::time_point& timeoutTime)
{
	if( DataReceivePending(pSocket) )
	{
		DataReceive(pSocket, pendingRcv);
		// Refuse the connection before receiving more, this size from the other side decides
		// how much is written into the command
		pendingRcv.bError |= pendingRcv.SizeCurrent >= sizeof(CmdHeader) && pendingRcv.pCommand->mSize != sizeof(CmdVersion);
	}
	else
	{
		std::this_thread::sleep_for(std::chrono::microseconds(250));
		pendingRcv.bError |= std::chrono::steady_clock::now() >= timeoutTime;
	}
	return !pendingRcv.IsDone() && pendingRcv.pCommand->mType == CmdHeader::eCommands::Version;
}

}}} // namespace NetImgui::Internal::Network
