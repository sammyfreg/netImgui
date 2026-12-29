//=================================================================================================
// SAMPLE SEND FILE
//-------------------------------------------------------------------------------------------------
// Demonstrate how a client can send a file to the computer running the NetImgui Server, with
// 'NetImgui::SendFile'. The server user picks where to save it, or refuses it.
//
// This feature is disabled by default and needs 'NETIMGUI_SENDFILE_ENABLED=1' when compiling both:
//	- The client:	Already done for this sample, in its project settings ('netImgui.sharpmake.cs').
//					NetImgui sources are compiled with the sample (same as 'SampleSingleInclude'),
//					since the NetImgui library shared by the other samples has it disabled.
//	- The server:	Uncomment the define in 'NetImgui_Config.h' and compile the NetImguiServer.
//=================================================================================================
#define NETIMGUI_IMPLEMENTATION
#include <NetImgui_Api.h>
#include <string>
#include "../Common/Sample.h"

//=================================================================================================
// SAMPLE CLASS
//=================================================================================================
class SampleSendFile : public Sample::Base
{
public:
						SampleSendFile() : Base("SampleSendFile") {}
	virtual void		Draw() override;

protected:
	void				SendFile(const char* filename, const std::string& content);

	char				mFolder[128]	= {"Sample"};	//!< Added by the server to its own receive folder
	char				mText[1024]		= {"This text was written on the client,\nand saved on the server."};
	std::string			mStatus			= "Nothing sent yet";
};

//=================================================================================================
// GET SAMPLE
// Each project must return a valid sample object
//=================================================================================================
Sample::Base& GetSample()
{
	static SampleSendFile sample;
	return sample;
}

//=================================================================================================
// Generate the content of a small image, using the BMP format
//=================================================================================================
static std::string CreateImage()
{
	constexpr uint32_t kSize		= 256;			// Width and height, multiple of 4 to not need padding between lines
	constexpr uint32_t kHeaderSize	= 14 + 40;
	std::string content;
	auto addValue = [&content](uint32_t value, int byteCount)
	{
		for(int i(0); i < byteCount; ++i){
			content.push_back(static_cast<char>((value >> (i*8)) & 0xFF));
		}
	};

	// File header
	content.append("BM");
	addValue(kHeaderSize + kSize*kSize*3, 4);		// File size
	addValue(0, 4);									// Reserved
	addValue(kHeaderSize, 4);						// Pixels position
	// Image header
	addValue(40, 4);								// Header size
	addValue(kSize, 4);								// Width
	addValue(kSize, 4);								// Height
	addValue(1, 2);									// Planes
	addValue(24, 2);								// Bits per pixel
	for(int i(0); i < 6; ++i){
		addValue(0, 4);								// Default values (no compression, no palette)
	}
	// Pixels
	for(uint32_t y(0); y < kSize; ++y)
	{
		for(uint32_t x(0); x < kSize; ++x)
		{
			addValue(((x/32 + y/32) & 1) ? 0xFF : 0x40, 1);	// Blue
			addValue(y, 1);									// Green
			addValue(x, 1);									// Red
		}
	}
	return content;
}

//=================================================================================================
// Send a file, and keep the result to display it
//=================================================================================================
void SampleSendFile::SendFile(const char* filename, const std::string& content)
{
	// The data is copied by this call, it doesn't have to stay valid until the file is sent
	if( NetImgui::SendFile(filename, mFolder, content.data(), content.size()) ){
		// There's no way of knowing the answer of the server user
		mStatus = std::string("Sent '") + filename + "', look at the server to save it";
	}
	else if( !NetImgui::IsConnected() ){
		mStatus = "Failed: Not connected to a server";
	}
	else{
		mStatus = "Failed: Type of file is blocked, server doesn't accept files from this client, file is bigger than the server maximum, or too many are still waiting to be sent";
	}
}

//=================================================================================================
// Function used by the sample, to draw all ImGui Content
//=================================================================================================
void SampleSendFile::Draw()
{
	//---------------------------------------------------------------------------------------------
	// (1) Start a new Frame.
	//---------------------------------------------------------------------------------------------
	ImGui::NewFrame();

	//---------------------------------------------------------------------------------------------
	// (2) Draw ImGui Content
	//---------------------------------------------------------------------------------------------
	Base::Draw_Connect(); //Note: Connection to remote server done in there

	ImGui::SetNextWindowPos(ImVec2(32,48), ImGuiCond_Once);
	ImGui::SetNextWindowSize(ImVec2(600,700), ImGuiCond_Once);
	if( ImGui::Begin("Sample Send File", nullptr) )
	{
		const ImVec4 kColorTitle(0.1f, 1.f, 0.1f, 1.f);
		ImGui::TextColored(kColorTitle, "Demonstration of sending files to the server.");
		ImGui::TextWrapped(	"The server user gets a file dialog, to pick where to save the file or to refuse it."
							"\n\nThe server must be compiled with 'NETIMGUI_SENDFILE_ENABLED' set to 1 (disabled by default), and only accepts files from its local network by default.");
		ImGui::NewLine();

		ImGui::TextColored(kColorTitle, "Folder suggested to the server");
		ImGui::InputText("##Folder", mFolder, sizeof(mFolder));
		if( ImGui::IsItemHovered() ){
			ImGui::SetTooltip("Added to the receive folder of the server settings.\nIgnored when it isn't relative, or uses '..'");
		}
		ImGui::NewLine();

		ImGui::TextColored(kColorTitle, "Files");
		ImGui::InputTextMultiline("##Text", mText, sizeof(mText), ImVec2(-1.f, 80.f));
		if( !NetImgui::IsConnected() ){
			ImGui::TextWrapped("Connect to a NetImgui Server first, to test sending files.");
		}
		else{
			if( ImGui::Button("Send text") ){
				SendFile("SampleText.txt", mText);
			}
			ImGui::SameLine();
			if( ImGui::Button("Send image") ){
				SendFile("SampleImage.bmp", CreateImage());
			}
			ImGui::SameLine();
			if( ImGui::Button("Send script") ){
				SendFile("SampleScript.bat", "@echo off\r\necho Hello from the NetImgui client\r\npause\r\n");
			}
			if( ImGui::IsItemHovered() ){
				ImGui::SetTooltip("Always fails, to show that files able to run something (.bat, .exe, ...) are blocked.");
			}
			ImGui::NewLine();

			ImGui::TextColored(kColorTitle, "Last result");
			ImGui::TextWrapped("%s", mStatus.c_str());
		}
	}
	ImGui::End();

	//---------------------------------------------------------------------------------------------
	// (3) Finish the frame
	//---------------------------------------------------------------------------------------------
	ImGui::Render();
}
