#include "NetImgui_Shared.h"

#if NETIMGUI_ENABLED && NETIMGUI_WINSOCKET_ENABLED
#include "NetImgui_WarningDisableStd.h"
#include <WinSock2.h>
#include <WS2tcpip.h>

#if defined(_MSC_VER)
#pragma comment(lib, "ws2_32")
#endif

#include "NetImgui_CmdPackets.h"

namespace NetImgui { namespace Internal { namespace Network
{
//=================================================================================================
// Wrapper around native socket object and init some socket options
//=================================================================================================
struct SocketInfo
{
	SocketInfo(SOCKET socket)
	: mSocket(socket)
	{
		u_long kNonBlocking = true;
		ioctlsocket(mSocket, static_cast<long>(FIONBIO), &kNonBlocking);

		constexpr DWORD	kComsNoDelay = 1;
		setsockopt(mSocket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&kComsNoDelay), sizeof(kComsNoDelay));

		const int kComsSendBuffer = static_cast<int>(2*kSendSizeMax);
		setsockopt(mSocket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&kComsSendBuffer), sizeof(kComsSendBuffer));

		//constexpr int	kComsRcvBuffer = 1014*1024;
		//setsockopt(mSocket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&kComsRcvBuffer), sizeof(kComsRcvBuffer));
	}

	static constexpr int32_t kSendSizeMax = 1024*1024;	// Limit tx data to avoid socket error on large amount (texture)
	SOCKET		mSocket;						// Must stay first, 'HAL_GetSocketInfo' reads it
	SocketInfo*	mpListenIPv6	= nullptr;	// Only on a listening IPv4 socket: its IPv6 counterpart (when available)
};

//=================================================================================================
// Initialize the network library
//=================================================================================================
bool Startup()
{
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2,2),&wsa) != 0)
		return false;

	return true;
}

//=================================================================================================
// Release the network library
//=================================================================================================
void Shutdown()
{
	WSACleanup();
}

//=================================================================================================
// Try establishing a connection to a remote client at given address
//=================================================================================================
SocketInfo* Connect(const char* ServerHost, uint32_t ServerPort)
{
	const timeval kConnectTimeout	= {1, 0}; // Waiting 1 seconds before failing connection attempt
	u_long kNonBlocking				= true;
	char		zPortName[32]		= {};
	addrinfo	hints				= {};
	addrinfo*	pResults			= nullptr;
	SocketInfo* pSocketInfo			= nullptr;
	bool		bTriedIPv4			= false;

	hints.ai_family					= AF_UNSPEC; // Allow IPv4 or IPv6
	hints.ai_socktype				= SOCK_STREAM;
	NetImgui::Internal::StringFormat(zPortName, "%u", ServerPort);
	if( getaddrinfo(ServerHost, zPortName, &hints, &pResults) != 0 ){
		return nullptr;
	}

	// Try IPv4 addresses first. Older NetImgui versions only listen on these, and Windows takes
	// longer than our timeout to report a refused connection (would delay every 'localhost' connection)
	for(int family : {AF_INET, AF_INET6})
	{
		for(addrinfo* pResultCur = pResults; pResultCur && !pSocketInfo; pResultCur = pResultCur->ai_next)
		{
			if( pResultCur->ai_family != family ){
				continue;
			}

			// 'localhost' gives both loopback addresses. NetImgui always listens on the IPv4 one,
			// so when it failed, there's no need to spend another timeout on the IPv6 one
			if( family == AF_INET6 && bTriedIPv4 && IN6_IS_ADDR_LOOPBACK(&reinterpret_cast<const sockaddr_in6*>(pResultCur->ai_addr)->sin6_addr) ){
				continue;
			}

			// A socket only supports 1 address family, and can't be used again after a failed attempt
			SOCKET ClientSocket = socket(pResultCur->ai_family, pResultCur->ai_socktype, pResultCur->ai_protocol);
			if( ClientSocket == INVALID_SOCKET ){
				continue;
			}

			ioctlsocket(ClientSocket, static_cast<long>(FIONBIO), &kNonBlocking);
			int Result		= connect(ClientSocket, pResultCur->ai_addr, static_cast<int>(pResultCur->ai_addrlen));
			bool Connected	= Result != SOCKET_ERROR;
			bTriedIPv4		|= family == AF_INET;

			// Not connected yet, wait some time before bailing out
			if( Result == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK )
			{
				fd_set SocketSet;
				FD_ZERO(&SocketSet);
				FD_SET(ClientSocket, &SocketSet);
				Result		= select(0, nullptr, &SocketSet, nullptr, &kConnectTimeout);
				Connected	= Result == 1; // when 1 socket ready for write, otherwise it's -1 or 0
			}

			if( Connected ){
				pSocketInfo = netImguiNew<SocketInfo>(ClientSocket);
			}
			else{
				closesocket(ClientSocket);
			}
		}
	}
	freeaddrinfo(pResults);
	return pSocketInfo;
}

//=================================================================================================
// Open a listening socket on an IPv4 or IPv6 address
//=================================================================================================
static SocketInfo* ListenOpen(const sockaddr* pAddress, int addressSize)
{
	SOCKET ListenSocket = socket(pAddress->sa_family, SOCK_STREAM, IPPROTO_TCP);
	if( ListenSocket != INVALID_SOCKET )
	{
		// IPv4 has its own socket, don't let the IPv6 one handle it too
		if( pAddress->sa_family == AF_INET6 )
		{
			constexpr DWORD kIPv6Only = 1;
			setsockopt(ListenSocket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&kIPv6Only), sizeof(kIPv6Only));
		}

	#if NETIMGUI_FORCE_TCP_LISTEN_BINDING
		constexpr BOOL ReUseAdrValue(true);
		setsockopt(ListenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&ReUseAdrValue), sizeof(ReUseAdrValue));
	#endif
		if(	bind(ListenSocket, pAddress, addressSize) != SOCKET_ERROR &&
			listen(ListenSocket, 0) != SOCKET_ERROR )
		{
			return netImguiNew<SocketInfo>(ListenSocket);
		}
		closesocket(ListenSocket);
	}
	return nullptr;
}

//=================================================================================================
// Start waiting for connection request on this port, for both IPv4 and IPv6 (when available)
//=================================================================================================
SocketInfo* ListenStart(uint32_t ListenPort)
{
	sockaddr_in addressIPv4			= {};
	addressIPv4.sin_family			= AF_INET;
	addressIPv4.sin_addr.s_addr		= INADDR_ANY;
	addressIPv4.sin_port			= htons(static_cast<USHORT>(ListenPort));
	SocketInfo* pListenSocket		= ListenOpen(reinterpret_cast<const sockaddr*>(&addressIPv4), sizeof(addressIPv4));
	if( pListenSocket )
	{
		sockaddr_in6 addressIPv6	= {};
		addressIPv6.sin6_family		= AF_INET6;
		addressIPv6.sin6_addr		= in6addr_any;
		addressIPv6.sin6_port		= htons(static_cast<USHORT>(ListenPort));
		pListenSocket->mpListenIPv6	= ListenOpen(reinterpret_cast<const sockaddr*>(&addressIPv6), sizeof(addressIPv6));
	}
	return pListenSocket;
}

//=================================================================================================
// Establish a new connection to a remote request
//=================================================================================================
SocketInfo* ListenConnect(SocketInfo* ListenSocket)
{
	if( ListenSocket )
	{
		SOCKET ClientSocket = accept(ListenSocket->mSocket, nullptr, nullptr);
		if (ClientSocket != INVALID_SOCKET)
		{
			return netImguiNew<SocketInfo>(ClientSocket);
		}
		return ListenConnect(ListenSocket->mpListenIPv6);
	}
	return nullptr;
}

//=================================================================================================
// Close a connection and free allocated object
//=================================================================================================
void Disconnect(SocketInfo* pClientSocket)
{
	if( pClientSocket )
	{
		Disconnect(pClientSocket->mpListenIPv6);
		shutdown(pClientSocket->mSocket, SD_BOTH);
		closesocket(pClientSocket->mSocket);
		netImguiDelete(pClientSocket);
	}
}

//=================================================================================================
// Return true if data has been received, or there's a connection error
//=================================================================================================
bool DataReceivePending(SocketInfo* pClientSocket)
{
	const timeval kConnectTimeout = {0, 0}; // No wait time
	if( pClientSocket )
	{
		fd_set fdSetRead;
		fd_set fdSetErr;
		FD_ZERO(&fdSetRead);
		FD_ZERO(&fdSetErr);
		FD_SET(pClientSocket->mSocket, &fdSetRead);
		FD_SET(pClientSocket->mSocket, &fdSetErr);

		// Note: return true if data ready or connection error (to exit parent loop waiting on data)
		int result = select(0, &fdSetRead, nullptr, &fdSetErr, &kConnectTimeout);
		return result != 0;
	}
	return true;
}

//=================================================================================================
// Receive as much as possible a command and keep track of transfer status
//=================================================================================================
void DataReceive(SocketInfo* pClientSocket, NetImgui::Internal::PendingCom& PendingComRcv)
{
	// Invalid command
	if( !pClientSocket || !PendingComRcv.pCommand || !pClientSocket->mSocket ){
		PendingComRcv.bError = true;
		return;
	}

	// Receive data from remote connection
	int resultRcv = recv(	pClientSocket->mSocket,
							&reinterpret_cast<char*>(PendingComRcv.pCommand)[PendingComRcv.SizeCurrent],
							static_cast<int>(PendingComRcv.GetSizeExpected()-PendingComRcv.SizeCurrent),
							0);

	// Note: 'DataReceive' is called after pending data has been confirm.
	//		 0 received data means connection lost
	if( resultRcv != SOCKET_ERROR ){
		PendingComRcv.SizeCurrent	+= static_cast<size_t>(resultRcv);
		PendingComRcv.bError		|= resultRcv <= 0; // Error if no data read since DataReceivePending() said there was some available
	}
	// Connection error, abort transmission
	else if( WSAGetLastError() != WSAEWOULDBLOCK ){
		PendingComRcv.bError = true;
	}
}

//=================================================================================================
// Receive as much as possible a command and keep track of transfer status
//=================================================================================================
void DataSend(SocketInfo* pClientSocket, NetImgui::Internal::PendingCom& PendingComSend)
{
	// Invalid command
	if( !pClientSocket || !PendingComSend.pCommand || !pClientSocket->mSocket ){
		PendingComSend.bError = true;
		return;
	}

	// Send data to remote connection
	int sizeToSend	= static_cast<int>(PendingComSend.pCommand->mSize-PendingComSend.SizeCurrent);
	sizeToSend		= sizeToSend > SocketInfo::kSendSizeMax ? SocketInfo::kSendSizeMax : sizeToSend;
	int resultSent	= send(	pClientSocket->mSocket,
							&reinterpret_cast<char*>(PendingComSend.pCommand)[PendingComSend.SizeCurrent],
							sizeToSend,
							0);

	if( resultSent != SOCKET_ERROR ){
		PendingComSend.SizeCurrent += static_cast<size_t>(resultSent);
	}
	// Connection error, abort transmission
	else if( WSAGetLastError() != WSAEWOULDBLOCK ){
		PendingComSend.bError = true;
	}
}

}}} // namespace NetImgui::Internal::Network

#include "NetImgui_WarningReenable.h"
#else

// Prevents Linker warning LNK4221 in Visual Studio (This object file does not define any previously undefined public symbols, so it will not be used by any link operation that consumes this library)
extern int sSuppresstLNK4221_NetImgui_NetworkWin23;
int sSuppresstLNK4221_NetImgui_NetworkWin23(0);

#endif // #if NETIMGUI_ENABLED && NETIMGUI_WINSOCKET_ENABLED
