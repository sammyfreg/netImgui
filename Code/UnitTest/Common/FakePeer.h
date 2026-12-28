#pragma once

//=================================================================================================
// FAKE PEER
//-------------------------------------------------------------------------------------------------
// Connection handling shared by 'FakeServer' and 'FakeClient'.
// It has no thread of its own: the test calls 'Update()' (or a method waiting on something),
// so the test always controls when an answer is sent, or stays silent.
//
// Must be included after 'NetImgui_Api.h' with 'NETIMGUI_IMPLEMENTATION' defined, since it relies
// on NetImgui internals (commands and network code).
//=================================================================================================
#include "UnitTest.h"
#include <random>

namespace NetImguiTest
{

namespace Internal	= NetImgui::Internal;
namespace Network	= NetImgui::Internal::Network;

//=================================================================================================
// Port not used by anything at the moment.
// Not letting the OS pick one, because it could then give the same port to an outgoing connection
// (or to another test program) before we start listening on it. Uses a random port instead, below
// the range that Windows, Linux and macOS automatically assign.
//=================================================================================================
inline uint32_t GetFreePort()
{
	constexpr uint32_t kPortFirst = 20000, kPortCount = 12000;
	static std::random_device sRandom;
	for(int i(0); i<100; ++i)
	{
		const uint32_t port		= kPortFirst + sRandom() % kPortCount;
		auto freeSocket			= socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		sockaddr_in address		= {};
		address.sin_family		= AF_INET;
		address.sin_addr.s_addr	= htonl(INADDR_LOOPBACK);
		address.sin_port		= htons(static_cast<uint16_t>(port));
		const bool bIsFree		= bind(freeSocket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
	#if NETIMGUI_WINSOCKET_ENABLED
		closesocket(freeSocket);
	#else
		close(freeSocket);
	#endif
		if( bIsFree ){
			return port;
		}
	}
	REQUIRE(!"No free port found");
	return 0;
}

//=================================================================================================
// False when IPv6 is disabled on this computer, tests relying on it should then be skipped
//=================================================================================================
inline bool IsIPv6Available()
{
	auto testSocket			= socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
	sockaddr_in6 address	= {};
	address.sin6_family		= AF_INET6;
	address.sin6_addr		= in6addr_loopback;
	const bool bAvailable	= bind(testSocket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
#if NETIMGUI_WINSOCKET_ENABLED
	closesocket(testSocket);
#else
	close(testSocket);
#endif
	if( !bAvailable ){
		printf("         Skipped, IPv6 is not available\n");
	}
	return bAvailable;
}

//=================================================================================================
class FakePeer
//=================================================================================================
{
public:
	FakePeer() = default;
	virtual ~FakePeer(){ CloseConnection(); StopListening(); }

	bool IsConnected()const { return mpSocket != nullptr; }

	//---------------------------------------------------------------------------------------------
	// Listen for connections on 'mPort', picking a free port the first time
	//---------------------------------------------------------------------------------------------
	bool Listen()
	{
		StopListening();
		mPort			= mPort == 0 ? GetFreePort() : mPort;
		mpSocketListen	= Network::ListenStart(mPort);
		return mpSocketListen != nullptr;
	}

	void StopListening()
	{
		Network::Disconnect(mpSocketListen);
		mpSocketListen = nullptr;
	}

	//---------------------------------------------------------------------------------------------
	// Accept a pending connection, without answering it
	//---------------------------------------------------------------------------------------------
	bool Accept(int timeoutMs = 5000)
	{
		CloseConnection();
		return WaitUntil([this](){ return (mpSocket = Network::ListenConnect(mpSocketListen)) != nullptr; }, timeoutMs);
	}

	void CloseConnection()
	{
		if( mPendingRcv.bAutoFree ){
			Internal::netImguiDeleteSafe(mPendingRcv.pCommand);
		}
		mPendingRcv	= Internal::PendingCom();
		Network::Disconnect(mpSocket);
		mpSocket	= nullptr;
	}

	//---------------------------------------------------------------------------------------------
	// Send a command and wait for it to be entirely gone
	//---------------------------------------------------------------------------------------------
	bool Send(Internal::CmdHeader& command)
	{
		Internal::PendingCom pendingSend;
		pendingSend.pCommand = &command;
		return WaitUntil([&](){ Network::DataSend(mpSocket, pendingSend); return pendingSend.IsDone(); }) && !pendingSend.IsError();
	}

	//---------------------------------------------------------------------------------------------
	// Send some data as is, not always a valid command
	//---------------------------------------------------------------------------------------------
	bool SendData(const void* pData, size_t dataSize)
	{
		size_t sizeSent = 0;
		return WaitUntil([&]()
		{
			const auto result	= send(mpSocket->mSocket, reinterpret_cast<const char*>(pData) + sizeSent, static_cast<int>(dataSize - sizeSent), 0);
			sizeSent			+= result > 0 ? static_cast<size_t>(result) : 0;
			return sizeSent == dataSize;
		});
	}

	//---------------------------------------------------------------------------------------------
	// Send a command with only its header, claiming to be of a certain size
	//---------------------------------------------------------------------------------------------
	bool SendHeader(Internal::CmdHeader::eCommands type, uint32_t claimedSize)
	{
		Internal::CmdHeader header(type, 0);
		header.mSize = claimedSize;
		return SendData(&header, sizeof(header));
	}

	//---------------------------------------------------------------------------------------------
	// Wait for 1 command of a known type (used by the handshake)
	//---------------------------------------------------------------------------------------------
	bool Receive(Internal::CmdHeader& command, int timeoutMs = 5000)
	{
		Internal::PendingCom pendingRcv;
		pendingRcv.pCommand = &command;
		return WaitUntil([&]()
		{
			if( Network::DataReceivePending(mpSocket) ){
				Network::DataReceive(mpSocket, pendingRcv);
			}
			return pendingRcv.IsDone();
		}, timeoutMs) && !pendingRcv.IsError();
	}

	//---------------------------------------------------------------------------------------------
	// Process every command already received
	//---------------------------------------------------------------------------------------------
	void Update()
	{
		while( mpSocket && Network::DataReceivePending(mpSocket) )
		{
			if( mPendingRcv.IsIdle() ){
				mCmdHeaderRcv			= Internal::CmdHeader();
				mPendingRcv.pCommand	= &mCmdHeaderRcv;
			}

			Network::DataReceive(mpSocket, mPendingRcv);
			if( mPendingRcv.IsError() ){
				CloseConnection();
				return;
			}

			// Header received, make room for the entire command
			if( mPendingRcv.pCommand == &mCmdHeaderRcv && mPendingRcv.SizeCurrent == sizeof(mCmdHeaderRcv) && mCmdHeaderRcv.mSize > sizeof(mCmdHeaderRcv) )
			{
				auto pCommand			= reinterpret_cast<Internal::CmdHeader*>(Internal::netImguiSizedNew<uint8_t>(mCmdHeaderRcv.mSize));
				*pCommand				= mCmdHeaderRcv;
				mPendingRcv.pCommand	= pCommand;
				mPendingRcv.bAutoFree	= true;
			}

			if( mPendingRcv.IsDone() )
			{
				Internal::CmdHeader* pCommand	= mPendingRcv.pCommand;
				const bool bAllocated			= mPendingRcv.bAutoFree;
				mPendingRcv						= Internal::PendingCom();
				if( bAllocated ){
					ProcessCommand(pCommand);
				}
			}
		}
	}

	uint32_t					mPort			= 0;	// Port listened on
	uint8_t						mPadding[4]		= {};	// Keeps 'mCmdHeaderRcv' aligned to 8 bytes, on 32 and 64 bits

protected:
	virtual void ProcessCommand(Internal::CmdHeader* pCommand) = 0; // Must take ownership of the command

	Network::SocketInfo*		mpSocket		= nullptr;
	Network::SocketInfo*		mpSocketListen	= nullptr;

private:
	Internal::CmdHeader			mCmdHeaderRcv;
	Internal::PendingCom		mPendingRcv;

	FakePeer(const FakePeer&)		= delete;
	void operator=(const FakePeer&)	= delete;
};

} // namespace NetImguiTest
