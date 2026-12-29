#pragma once

#include "NetImgui_Shared.h"
#include "NetImgui_CmdPackets.h"

namespace NetImgui { namespace Internal { namespace Network
{

struct SocketInfo;

bool		Startup				(void);
void		Shutdown			(void);

SocketInfo* Connect				(const char* ServerHost, uint32_t ServerPort);	// Communication Socket expected to be blocking
SocketInfo* ListenConnect		(SocketInfo* ListenSocket);						// Communication Socket expected to be blocking
SocketInfo* ListenStart			(uint32_t ListenPort);							// Listening Socket expected to be non blocking
void		Disconnect			(SocketInfo* pClientSocket);

bool		DataReceivePending	(SocketInfo* pClientSocket);								// True if some new data if waiting to be processed from remote connection
void		DataReceive			(SocketInfo* pClientSocket, PendingCom& PendingComRcv);		// Try reading X amount of bytes from remote connection, but can fall short.
void		DataSend			(SocketInfo* pClientSocket, PendingCom& PendingComSend);	// Try sending X amount of bytes to remote connection, but can fall short.

//=================================================================================================
// Communication code shared by the Client and the Server.
// Handshake and command transfers are the same on both sides, only the processing of the
// received commands and the handling of errors differ.
//=================================================================================================
// Release the memory of a finished transfer (when owned by it) and get ready for the next one
inline void CommandEndPendingCom(PendingCom& pendingCom);

// Read as much as possible of the next command, without waiting for it to be entirely received.
// The command is ready to be processed (or has failed) once 'pendingRcv.IsDone()' is true,
// and 'CommandEndPendingCom' must then be called. To keep the command, set 'bAutoFree' to false.
// 'cmdHeader' is where the header is received, before knowing the size of the command
inline void CommandReceive(SocketInfo* pSocket, PendingCom& pendingRcv, CmdHeader& cmdHeader, uint64_t fileSizeMax=0);

// Receive what is available of the handshake of the other side, idling a little when there is
// nothing. Returns true while there is more to receive, letting the caller decide when to give up.
// 'pendingRcv.pCommand' must point to a 'CmdVersion'. Its 'bError' is set when the other side
// stayed silent past 'timeoutTime', or sent a size not matching 'CmdVersion'
inline bool CommandReceiveHandshakeStep(SocketInfo* pSocket, PendingCom& pendingRcv, const std::chrono::steady_clock::time_point& timeoutTime);

}}} // namespace NetImgui::Internal::Network

#include "NetImgui_Network.inl"
