#pragma once

//=================================================================================================
// LOOPBACK ONLY
//-------------------------------------------------------------------------------------------------
// NetImgui listens on 'INADDR_ANY' (every network interfaces), which triggers a Windows Firewall
// prompt. Replaces it with 127.0.0.1, so tests are never reachable from the network.
//
// Must be included before 'NetImgui_Api.h'
//=================================================================================================
#if defined(_WIN32)
	#ifndef WIN32_LEAN_AND_MEAN
	#define WIN32_LEAN_AND_MEAN
	#endif
	#include <WinSock2.h>
	#include <WS2tcpip.h>
#else
	#include <netinet/in.h>
#endif
#undef INADDR_ANY
#define INADDR_ANY 0x0100007F	// In network order
