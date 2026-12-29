#pragma once

#include <string>
#include <NetImgui_Api.h>
#include "NetImguiServer_App.h"

namespace NetImguiServer { namespace Network
{
// Initialize application's networking
bool		Startup();

// Shutdown application's networking
void		Shutdown();

// True if this application is actively waiting for clients to reach it
// Note: False when unable to open listen socket (probably because port number alreay in use)
bool		IsWaitingForConnection();

#if NETIMGUI_SERVER_APPROVAL_ENABLED
// Unknown client waiting for the user to accept its connection
struct ApprovalRequest
{
	std::string	mAddress;		// Numeric address, identifies the request
	std::string	mHostName;
	std::string	mClientName;	// Provided by the client, can't be trusted
};

// Get the oldest request without an answer. Return false when there's none
bool		GetApprovalRequest(ApprovalRequest& outRequest);

// Answer of the user, for every client of this address until the application closes
void		SetApproval(const std::string& address, bool bAllowed);
#endif

// Total amount of data sent to clients since start
uint64_t	GetStatsDataSent();

// Total amount of data received from clients since start
uint64_t	GetStatsDataRcvd();

}} // namespace NetImguiServer { namespace Network
