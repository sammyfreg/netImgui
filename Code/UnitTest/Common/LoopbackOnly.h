#pragma once

//=================================================================================================
// LOOPBACK ONLY
//-------------------------------------------------------------------------------------------------
// NetImgui listens on 'INADDR_ANY' and 'in6addr_any' (every network interfaces), which triggers a
// Windows Firewall prompt. Replaces them with 127.0.0.1 and ::1, so tests are never reachable from
// the network.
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
#undef in6addr_any
#define in6addr_any in6addr_loopback
