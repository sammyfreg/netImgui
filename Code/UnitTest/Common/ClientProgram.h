#pragma once

//=================================================================================================
// CLIENT PROGRAM
//-------------------------------------------------------------------------------------------------
// Minimal program using NetImgui, with its own Dear ImGui context and no rendering.
//
// Must be included after 'NetImgui_Api.h' with 'NETIMGUI_IMPLEMENTATION' defined
//=================================================================================================
#include "UnitTest.h"

namespace NetImguiTest
{

const ImVec2 kLocalDisplaySize(640.f, 480.f);

// Note: The created context becomes the current one
inline void ClientStartup()
{
	ImGuiContext* pContext	= ImGui::CreateContext();
	ImGui::SetCurrentContext(pContext); // Not done by 'CreateContext' when there's already one
	ImGuiIO& io				= ImGui::GetIO();
	io.IniFilename			= nullptr;
	io.DisplaySize			= kLocalDisplaySize;
	io.BackendFlags			|= ImGuiBackendFlags_RendererHasTextures;
	REQUIRE(NetImgui::Startup());
}

inline void ClientShutdown()
{
	NetImgui::Shutdown();
	for(ImTextureData* pTexture : ImGui::GetPlatformIO().Textures){
		pTexture->SetTexID(ImTextureID_Invalid);
		pTexture->SetStatus(ImTextureStatus_Destroyed);
	}
	ImGui::DestroyContext();
}

//=================================================================================================
// Texture handling normally done by the renderer backend
//=================================================================================================
inline void ClientUpdateTextures()
{
	static ImTextureID sNextID = 1;
	for(ImTextureData* pTexture : ImGui::GetPlatformIO().Textures)
	{
		if( pTexture->Status == ImTextureStatus_WantCreate ){
			pTexture->SetTexID(sNextID++);
			pTexture->SetStatus(ImTextureStatus_OK);
		}
		else if( pTexture->Status == ImTextureStatus_WantUpdates ){
			pTexture->SetStatus(ImTextureStatus_OK);
		}
		else if( pTexture->Status == ImTextureStatus_WantDestroy && pTexture->UnusedFrames > 0 ){
			pTexture->SetTexID(ImTextureID_Invalid);
			pTexture->SetStatus(ImTextureStatus_Destroyed);
		}
	}
}

//=================================================================================================
// Window with some content that only depends on the text
//=================================================================================================
inline void DrawWindow(const char* text)
{
	ImGui::SetNextWindowPos(ImVec2(20.f, 20.f));
	ImGui::SetNextWindowSize(ImVec2(300.f, 100.f));
	ImGui::Begin("Test Window", nullptr, ImGuiWindowFlags_NoSavedSettings);
	ImGui::TextUnformatted(text);
	ImGui::End();
}

//=================================================================================================
// Draw 1 frame, unless it must be skipped.
// Skipped frames are expected while connected, until the server wants a new one
//=================================================================================================
template <typename TDraw>
bool TryDrawFrame(TDraw drawContent)
{
	if( !NetImgui::NewFrame(true) ){
		return false;
	}
	drawContent();
	NetImgui::EndFrame();
	ClientUpdateTextures();
	return true;
}

template <typename TDraw>
void DrawFrame(TDraw drawContent)
{
	REQUIRE(WaitUntil([&](){ return TryDrawFrame(drawContent); }));
}

} // namespace NetImguiTest
