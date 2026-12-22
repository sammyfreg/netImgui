
#include "NetImgui_Network.h"

namespace NetImgui { namespace Internal { namespace Client {

bool ClientInfo::IsConnected()const
{
	return mpSocketComs.load() != nullptr;
}

bool ClientInfo::IsConnectPending()const
{
	return mbComInitActive || mpSocketPending.load() != nullptr || mpSocketListen.load() != nullptr;
}

bool ClientInfo::IsActive()const
{
	return mbClientThreadActive || mbListenThreadActive;
}

bool ClientInfo::IsContextOverriden()const
{
	return mSavedContextValues.mSavedContext;
}

// Connection identity (see 'mConnectionEpoch' in NetImgui_Client.h)
inline uint32_t ClientInfo::ConnectionTerminate()
{
	return mConnectionEpoch.fetch_add(1) + 1;
}

inline uint32_t ClientInfo::ConnectionStart()
{
	const uint32_t epoch	= mConnectionEpoch.load();
	mConnectionEpochActive	= epoch;
	return epoch;
}

inline bool ClientInfo::ConnectionIsTerminated(uint32_t epoch)const
{
	return mConnectionEpoch.load() != epoch;
}

}}} // namespace NetImgui::Internal::Client
