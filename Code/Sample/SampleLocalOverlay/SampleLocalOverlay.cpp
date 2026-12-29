//=================================================================================================
// SAMPLE LOCAL OVERLAY
//-------------------------------------------------------------------------------------------------
// Example of having 2 types of Dear ImGui content :
//	- Shared content :	Displayed locally when not connected, and on the NetImgui Server otherwise.
//	- Local content :	Always displayed locally, even while connected.
//
// NetImgui takes over the Dear ImGui context used to connect, and sends everything drawn with it to
// the Server. Local content needs somewhere else to go while connected, so this sample relies on
// a second Dear ImGui context, that NetImgui knows nothing about.
//
//					| Main Context						| Overlay Context
//	Not connected	| Shared + Local content (local)	| Unused
//	Connected		| Shared content (remote)			| Local content (local)
//
// Things to know when using 2 contexts :
//	- Each context needs its own backends, font atlas and copy of the style/config.
//	- Local inputs must only be sent to the context displayed locally. While connected, this also
//	  prevents the local mouse/keyboard from interfering with the ones received from the Server.
//	- Windows states (position, size, collapsed, scrolling, ...) are owned by a context, and not
//	  carried over when the local content moves to the other one. This sample avoids the problem by
//	  anchoring the overlay to a corner, and by keeping its values outside of Dear ImGui.
//=================================================================================================

#include <NetImgui_Api.h>
#include "../Common/Sample.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <d3d11.h>

extern ID3D11Device* g_pd3dDevice; // Created in 'main.cpp'

//=================================================================================================
// SAMPLE CLASS
//=================================================================================================
class SampleLocalOverlay : public Sample::Base
{
public:
						SampleLocalOverlay() : Base("SampleLocalOverlay") {}
	virtual bool		Startup() override;
	virtual void		Shutdown() override;
	virtual void		Draw() override;

protected:
	void				Draw_SharedContent();
	void				Draw_LocalContent();
	void				SetLocalContext(ImGuiContext* pContext);

	ImGuiContext*		mpContextMain		= nullptr;	// Context used by NetImgui. Displayed locally only when not connected
	ImGuiContext*		mpContextOverlay	= nullptr;	// Context always displayed locally. Only used while connected
	ImGuiContext*		mpContextLocal		= nullptr;	// Which of the 2 contexts is currently displayed locally and receiving local inputs

	// Values used by the UI, shared by both contexts
	bool				mbShowOverlay		= true;
	float				mOverlayAlpha		= 0.75f;
	int					mClickCount			= 0;
};

//=================================================================================================
// GET SAMPLE
// Each project must return a valid sample object
//=================================================================================================
Sample::Base& GetSample()
{
	static SampleLocalOverlay sample;
	return sample;
}

//=================================================================================================
// STARTUP
// Create the second context, with the same settings as the one created in 'main.cpp'
//=================================================================================================
bool SampleLocalOverlay::Startup()
{
	if( !Base::Startup() )
		return false;

	mpContextMain						= ImGui::GetCurrentContext();
	mpContextLocal						= mpContextMain;
	const ImGuiIO& mainIO				= ImGui::GetIO();
	const ImGuiStyle& mainStyle			= ImGui::GetStyle();
	void* pWindowHandle					= ImGui::GetMainViewport()->PlatformHandleRaw;

	mpContextOverlay					= ImGui::CreateContext();
	ImGui::SetCurrentContext(mpContextOverlay);
	ImGui::GetStyle()					= mainStyle;
	ImGuiIO& overlayIO					= ImGui::GetIO();
	overlayIO.ConfigFlags				= mainIO.ConfigFlags;
	overlayIO.ConfigDpiScaleFonts		= mainIO.ConfigDpiScaleFonts;
	overlayIO.ConfigDpiScaleViewports	= mainIO.ConfigDpiScaleViewports;
	overlayIO.IniFilename				= nullptr;	// Both contexts would overwrite the same settings file

	// Note:	Not sharing the font atlas between the 2 contexts. NetImgui tracks the textures of the
	//			main context, and the Server can use a different DPI than the local display.
	AddFont();

	// Backends keep their data in the active context, each one needs its own initialization
	ID3D11DeviceContext* pDeviceContext	= nullptr;
	g_pd3dDevice->GetImmediateContext(&pDeviceContext);
	ImGui_ImplWin32_Init(pWindowHandle);
	ImGui_ImplDX11_Init(g_pd3dDevice, pDeviceContext);
	pDeviceContext->Release();						// Backend kept its own reference

	ImGui::SetCurrentContext(mpContextMain);
	return true;
}

//=================================================================================================
// SHUTDOWN
// Note: Main context is released in 'main.cpp'
//=================================================================================================
void SampleLocalOverlay::Shutdown()
{
	Base::Shutdown();
	if( mpContextOverlay )
	{
		ImGui::SetCurrentContext(mpContextOverlay);
		ImGui_ImplDX11_Shutdown();
		ImGui_ImplWin32_Shutdown();
		ImGui::SetCurrentContext(mpContextMain);
		ImGui::DestroyContext(mpContextOverlay);
		mpContextOverlay = nullptr;
	}
}

//=================================================================================================
// SET LOCAL CONTEXT
// Select the context displayed locally and make it the active one.
// Must be called outside of a Dear ImGui frame.
//=================================================================================================
void SampleLocalOverlay::SetLocalContext(ImGuiContext* pContext)
{
	if( mpContextLocal != pContext )
	{
		// The previous context won't be told about the release of keys/buttons currently held, and
		// the new one could still have some from the last time it was used
		for( ImGuiContext* pContextClear : {mpContextMain, mpContextOverlay} )
		{
			ImGui::SetCurrentContext(pContextClear);
			ImGui::GetIO().ClearInputKeys();
			ImGui::GetIO().ClearInputMouse();
		}

		// 'main.cpp' already updated the backends this frame, but for the previous context
		mpContextLocal = pContext;
		ImGui::SetCurrentContext(pContext);
		ImGui_ImplDX11_NewFrame();
		ImGui_ImplWin32_NewFrame();
	}
	ImGui::SetCurrentContext(pContext);
}

//=================================================================================================
// SHARED CONTENT
// Displayed on the NetImgui Server when connected, and locally otherwise
//=================================================================================================
void SampleLocalOverlay::Draw_SharedContent()
{
	Base::Draw_Connect(); //Note: Connection to remote server done in there

	ImGui::SetNextWindowPos(ImVec2(32,48), ImGuiCond_Once);
	ImGui::SetNextWindowSize(ImVec2(600,450), ImGuiCond_Once);
	if( ImGui::Begin("Sample Local Overlay", nullptr) )
	{
		ImGui::TextColored(ImVec4(0.1f, 1, 0.1f, 1), "Demonstration of local only content.");
		ImGui::TextWrapped(	"This window is displayed on the NetImgui Server when connected, and locally otherwise. "
							"The overlay in the bottom left corner is always displayed locally.");
		ImGui::NewLine();
		ImGui::TextColored(ImVec4(0.1f, 1, 0.1f, 1), "Where are we drawing: ");
		ImGui::SameLine();
		ImGui::TextUnformatted(NetImgui::IsDrawingRemote() ? "Remote Draw" : "Local Draw");
		ImGui::NewLine();
		ImGui::TextWrapped("Both contents use the same values, letting the remote user control the local overlay.");
		ImGui::Checkbox("Show Overlay", &mbShowOverlay);
		ImGui::SliderFloat("Overlay Opacity", &mOverlayAlpha, 0.1f, 1.f);
		ImGui::Text("Overlay click count: %i", mClickCount);
	}
	ImGui::End();
}

//=================================================================================================
// LOCAL CONTENT
// Always displayed locally. This function doesn't need to know which context is active
//=================================================================================================
void SampleLocalOverlay::Draw_LocalContent()
{
	if( !mbShowOverlay )
		return;

	constexpr float kMargin						= 16.f;
	constexpr ImGuiWindowFlags kOverlayFlags	= ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize |
												  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
	const ImGuiViewport* pViewport				= ImGui::GetMainViewport();
	const ImVec2 cornerPos(pViewport->WorkPos.x + kMargin, pViewport->WorkPos.y + pViewport->WorkSize.y - kMargin);
	ImGui::SetNextWindowPos(cornerPos, ImGuiCond_Always, ImVec2(0.f, 1.f));
	ImGui::SetNextWindowBgAlpha(mOverlayAlpha);
	if( ImGui::Begin("Local Overlay", nullptr, kOverlayFlags) )
	{
		ImGui::TextColored(ImVec4(0.1f, 1, 0.1f, 1), "Local only content");
		ImGui::Separator();
		ImGui::Text("Status : %s", NetImgui::IsConnected() ? "Connected" : "Not connected");
		ImGui::Text("Context: %s", ImGui::GetCurrentContext() == mpContextMain ? "Main (shared with other content)" : "Overlay (local only)");
		if( ImGui::Button("Click me") )
		{
			mClickCount++;
		}
		ImGui::SameLine();
		ImGui::Text("Count: %i", mClickCount);
	}
	ImGui::End();
}

//=================================================================================================
// DRAW
// Note:	'main.cpp' sends the window inputs to the context left active by this function,
//			and displays its content.
//=================================================================================================
void SampleLocalOverlay::Draw()
{
	//---------------------------------------------------------------------------------------------
	// (1) Not connected (anymore), main context goes back to being displayed locally
	//---------------------------------------------------------------------------------------------
	if( !NetImgui::IsConnected() )
	{
		SetLocalContext(mpContextMain);
	}

	//---------------------------------------------------------------------------------------------
	// (2) Draw the main context
	// Note:	The connection status can change at any time from another thread. Once the frame is
	//			started, rely on 'IsDrawingRemote()' to know where its content is really going.
	// Note:	'NewFrame(true)' only returns false when connected and the Server isn't waiting for
	//			a new frame. Local content must still be drawn when this happens.
	//---------------------------------------------------------------------------------------------
	ImGui::SetCurrentContext(mpContextMain);
	bool bIsRemote = true;
	if( NetImgui::NewFrame(true) )
	{
		bIsRemote = NetImgui::IsDrawingRemote();
		Draw_SharedContent();
		if( !bIsRemote )
		{
			Draw_LocalContent();
		}
		NetImgui::EndFrame();

		// 'main.cpp' won't render this context while connected, but the backend must still process
		// its textures updates (font atlas). NetImgui already removed everything else to draw.
		if( bIsRemote )
		{
			ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		}
	}

	//---------------------------------------------------------------------------------------------
	// (3) Main context is used by the NetImgui Server, draw local content with the other context
	// Note:	Using regular Dear ImGui functions, since NetImgui isn't involved with this context
	//---------------------------------------------------------------------------------------------
	if( bIsRemote )
	{
		SetLocalContext(mpContextOverlay);
		ImGui::NewFrame();
		Draw_LocalContent();
		ImGui::Render();
	}
}
