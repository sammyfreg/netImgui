#pragma once

namespace NetImguiServer { namespace App { struct ServerTexture; } } // Forward Declare

namespace NetImguiServer { namespace UI
{
	constexpr uint32_t			kWindowDPIDefault	= 96;
	bool						Startup();
	void						Shutdown();
	ImVec4						DrawImguiContent();
	void						DrawCenteredBackground( const App::ServerTexture* Texture, const ImVec4& tint=ImVec4(1.f,1.f,1.f,1.f));
	float						GetDisplayFPS();
	enum class eLogType : uint8_t { Info, Error };
	void						Log(eLogType type, const char* format, ...) IM_FMTARGS(2);	// Add an entry to the 'Log' window (can be called from any thread)
	const App::ServerTexture*	GetBackgroundTexture();
}} // namespace NetImguiServer { namespace UI
