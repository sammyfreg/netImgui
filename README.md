<p align="center"><img src="https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/netImguiLogo.png" width=128 height=128></p>

# Summary

[![(Build VS2026 Main)](https://github.com/sammyfreg/netImgui/actions/workflows/msbuild_vs_main.yml/badge.svg?branch=master)](https://github.com/sammyfreg/netImgui/actions/workflows/msbuild_vs_main.yml)
[![(Build VS2026 Dev)](https://github.com/sammyfreg/netImgui/actions/workflows/msbuild_vs_dev.yml/badge.svg?branch=dev)](https://github.com/sammyfreg/netImgui/actions/workflows/msbuild_vs_dev.yml)

[![Release Version](https://img.shields.io/github/release/sammyfreg/netImgui.svg)](https://github.com/sammyfreg/netImgui/releases)
![Release Date](https://shields.io/github/release-date/sammyfreg/netImgui)
[![Downloads](https://shields.io/github/downloads/sammyfreg/netImgui/total)](https://github.com/sammyfreg/netImgui/releases)
[![Forks](https://img.shields.io/github/forks/sammyfreg/netImgui)](https://github.com/sammyfreg/netImgui/network/members)
![Stars](https://img.shields.io/github/stars/sammyfreg/netImgui)
[![License](https://img.shields.io/github/license/sammyfreg/netImgui)](https://github.com/sammyfreg/netImgui/blob/master/LICENSE.txt)

**NetImgui** is a library to remotely display and control **[Dear ImGui](https://github.com/ocornut/imgui)** menus with an associated **NetImgui Server** application. It is designed to integrate into an existing codebase with few changes. Any program using **Dear ImGui** can receive inputs from a remote PC and forward its UI rendering to it (*textures, vertices, indices, draw commands*).

![NetImgui](https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/netImgui1_7.png)

**Contents:** [Purpose](#purpose) · [How it works](#how-it-works) · [Integration](#integration) · [Connecting](#connecting) · [Building and samples](#building-and-samples) · [Related](#related) · [Release notes](#release-notes) · [Credits](#credits)

# Purpose
**NetImgui** was initially created to help game developers debug, from a PC, a game running on a console or smartphone, but its use extends to wider applications. The only requirements are a C++ program using **Dear ImGui**, and TCP/IP communications.

#### 1. UI for devices without display or input
Some applications have no display or input access, preventing feedback and easy control. It could be a program running on a [Raspberry Pi](https://www.raspberrypi.org/products/ "Raspberry Pi"), or [Unreal Engine](https://www.unrealengine.com "Unreal Engine") running in server mode. **NetImgui** displays a user interface with full control on your PC, while the logic remains in the client application.

**Note**: *SampleNoBackend demonstrates using **Dear ImGui** without any backend. It is a console application connecting to the **NetImgui Server** to draw its content, without the rendering and input backends usually required by **Dear ImGui**.*

#### 2. Ease of use
Even when inputs are available on a device (keyboard, gamepad, ...), they might not be convenient. Typing text is more comfortable on a physical keyboard than on a smartphone, or on a game console with a gamepad. The same applies to VR development.

#### 3. Declutter the display
**Dear ImGui** is often used to show debug information during development, but it can hide the regular content. **NetImgui** sends the UI to a remote window, leaving the original display clutter-free, with the whole screen available for more elaborate content.

###### Before
![DearImGui](https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/AppWithoutNetImgui.png)

###### With NetImgui
![NetImgui](https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/AppWithNetImguiGif.gif)

# How it works
One **NetImgui Server** works with one or more programs using the **NetImgui Client** code.

![NetImgui](https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/NetImguiExplanation.gif)

1. *(Server)* **Captures the user's mouse and keyboard inputs**
2. *(Server)* **Sends the inputs to the client and requests a draw update**
3. *(Client)* **Draws the *Dear ImGui* content normally** (without needing to display it)
4. *(Client)* **Sends the drawing results to the server**
5. *(Server)* **Receives the drawing results and displays them**
6. Back to step 1

#### Server platforms
The **NetImgui Server** is built for Windows (DirectX 11) by default. It can also be compiled for Mac, by enabling the GLFW_GL3 rendering API in *NetImguiServer_App.h*, but the Mac build is not covered by the automated builds and might need adjustments. Other operating systems need a few changes.

# Integration
1. Download the [latest version](https://github.com/sammyfreg/netImgui/releases "latest version") of the **NetImgui** library.
2. Add the content of ***Code\Client*** to your codebase.
3. In your codebase:
   - **Once**
     - Call `NetImgui::Startup()` *(at program start)*.
     - Call `NetImgui::ConnectToApp()` or `NetImgui::ConnectFromApp()`.
     - Call `NetImgui::Shutdown()` *(at program exit)*.
   - **Every frame**
     - Draw your **Dear ImGui** menus as usual.
     - *With **Dear ImGui** older than 1.81, or to support frame skipping:*
       - Replace the call to `ImGui::NewFrame()` with `NetImgui::NewFrame()`.
       - Replace the call to `ImGui::Render()` / `ImGui::EndFrame()` with `NetImgui::EndFrame()`.
4. Start the **NetImgui Server** application and connect your application to it.

```cpp
#include <NetImgui_Api.h>

// At program start
NetImgui::Startup();
NetImgui::ConnectToApp("MyApplication", "localhost");	// Server listens on port 8888 by default

// Every frame, unchanged Dear ImGui code (1.81+)
ImGui::NewFrame();
ImGui::ShowDemoWindow();
ImGui::Render();

// At program exit
NetImgui::Shutdown();
```

More details can be found on the [Wiki](https://github.com/sammyfreg/netImgui/wiki "Wiki") and in the samples.

# Connecting
A **NetImgui Server** and a **NetImgui Client** can be connected in 4 ways:

- **The Server waits for a connection**
  1. The Client calls `ConnectToApp()` with the Server address.
- **The Client calls `ConnectFromApp()`, then waits for a connection**
  2. The Server is configured with the Client's address and connects to it.
  3. The Server is launched with the Client's address on the command line.
  4. The Server receives the Client's address from another application, through the [Windows named pipe](https://docs.microsoft.com/en-us/windows/win32/ipc/named-pipes "Windows named pipe") `\\.\pipe\netImgui`.

The default ports are **8888** for the Server and **8889** for the Client.

**Security**: **NetImgui** has no authentication or encryption. Only use it on a trusted network.

**Advanced**: different **Dear ImGui** content can be displayed locally and remotely at the same time. Use `NetImgui::IsConnected()` and `NetImgui::IsDrawingRemote()` while drawing, to decide what to show.

# Building and samples
Library users only need the content of ***Code\Client***. To build the **NetImgui Server** and the samples, run *GenerateProject.bat* (Windows) or *GenerateProject.sh* (macOS), then open the solution generated in the *_projects* folder.

| Sample | Demonstrates |
|---|---|
| *SampleBasic* | Minimal integration of **NetImgui** |
| *SampleBackground* | Custom background color and texture |
| *SampleCompression* | Benefits of compressing the communications |
| *SampleDisabled* | Compiling with **NetImgui** disabled and **Dear ImGui** active |
| *SampleIndex* | Large draws, with 16 and 32 bit indices |
| *SampleLocalOverlay* | Local only content, displayed while connected |
| *SampleNewFrame* | Frame skipping |
| *SampleNoBackend* | Using **Dear ImGui** without any backend |
| *SampleSendFile* | Sending a file to the Server (disabled by default, both Client and Server need *NETIMGUI_SENDFILE_ENABLED=1*. The sample already sets it for its Client) |
| *SampleSingleInclude* | Single include integration |
| *SampleTextures* | Using textures |

#### Dear ImGui versions
- Tested against **Dear ImGui** versions **1.71** to **1.93.0**.
- Other versions should work without too much difficulty.
- See ***Build\GenerateCompatibilityTest.bat*** for the exact list of tested versions.

# Related
Projects making use of **NetImgui**.
- **[Unreal NetImgui](https://github.com/sammyfreg/UnrealNetImgui "UnrealNetImgui")**: **Unreal 4 plugin** adding access to **Dear ImGui** and **NetImgui**. Unlike the next plugin, it is a simple implementation with remote access only (no **Dear ImGui** drawing over the game).
- **[Unreal ImGui](https://github.com/segross/UnrealImGui/ "UnrealImGui")**: **Unreal 4 plugin** adding **Dear ImGui** drawing over your game and editor. The **net_imgui** branch of this repository includes **NetImgui** for remote access, ready to use.
- For **Unreal 4** developers with their own **Dear ImGui** integration, **[Unreal NetImgui](https://github.com/sammyfreg/UnrealNetImgui "UnrealNetImgui")** has an **ImGui Unreal Commands** window that can be of interest. Its code can easily be imported in your codebase, with no dependency on **Unreal NetImgui** itself.

![NetImgui](https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/UnrealCommandsFull.gif)



# Release notes
### To do
- Support of additional texture formats
- Handle Linear/sRGB vertex color format
- Add new **Dear ImGui** multi windows support (docking branch)
- ~~Add logging information to NetImgui Server Application~~
- ~~Commands to assign custom backgrounds~~
- ~~Add compression to data between Client and Server~~
- ~~Support of monitor DPI~~
- ~~Support for connection takeover~~

### Version 1.14

(2026/12/29)
- **New: send file data to the Server**
  - A Client can now send file content to the **NetImgui Server**, with **NetImgui::SendFile(...)**. The Server user chooses if they accept it and where to save it
  - ⚠️ **Disabled by default.** **Both the Client and the Server** must be compiled with *NETIMGUI_SENDFILE_ENABLED=1*
  - Receiving files is only supported by the Windows Server (needs additional HAL_ function implementation on other platforms)
- **Compatibility**
  - Communication protocol changed, **NetImgui Server** and **NetImgui Client** code must both be updated to 1.14
- **API Changes**
  - Added **NetImgui::SetClientName(...)**, to rename a Client, also while connected
  - Added **NetImgui::GetServerName()**, returning the user and computer name of the connected Server
  - Added **NetImgui::SetFocusOnConnect(...)**, to have the Server select the Client's window when it connects
	  - A newly connected Client no longer takes the selected tab by default
  - Added **NetImgui::SetKeyboardInputCallbacks(...)**, to let the application handle the keyboard input received from the Server
  - Added **NetImgui::SetClientPortRetry(...)** and *NETIMGUI_CLIENT_PORT_RETRY*
	  - A Client whose port is already taken now tries the next ones (10 by default)
- **Connections**
  - Added IPv6 support
	  - On Windows, IPv4 addresses are still tried first. Other systems use the order they are given in
  - One Server configuration can now reach multiple Clients running on the same host
	  - Each Client using `ConnectFromApp()` takes the first free port, starting from the one it asked for (8889 by default)
	  - The Server connects to every Client it finds from its configured port up to 10 ports further, without needing one configuration per Client
  - Improved communication reliability
	  - A connection that never answers no longer blocks the Server
	  - **NetImgui::Disconnect()** no longer blocks while a Server stays silent during the connection
	  - **NetImgui::ConnectToApp()** no longer returns false on a successful connection attempt
	  - Fixed low latency socket option (*TCP_NODELAY*) never being set on Windows
- **NetImgui Server**
  - Now asks for approval before accepting an unknown Client
	  - Clients on the same computer, or reached with a configuration, are accepted directly
	  - Can be disabled with *NETIMGUI_SERVER_APPROVAL_ENABLED=0*
  - Clipboard is only shared with the Client in use, and content marked as private by password managers is never sent
	  - Added a *'Share Clipboard'* setting, and *NETIMGUI_SERVER_CLIPBOARD_ENABLED=0* to remove the feature
  - Added a *'Log'* tab, replacing the *'Information'* window
  - Added *NETIMGUI_SERVER_APP_TITLE*, to override the main window title
  - Gamepad is only used while the Server window is in the foreground (Windows DirectX11 and GLFW builds)
  - Improved visibility of the selected tab
- **Dear ImGui support**
  - Added support for **Dear ImGui 1.93**
  - Added support for *IMGUI_DISABLE*
  - Added support for the configurable RGBA32 color format
- **Fixes**
  - Received commands are now validated, closing the connection instead of reading or writing out of bounds
  - Increased vertex position precision, to handle large screen resolutions and coordinates
  - Fixed multiple reconnection and disconnection issues
  - Fixed texture and command memory leaks, and textures missing after a Server takeover
  - Fixed keyboard, mouse click, scroll and clipboard paste issues
  - Fixed display corruption when turning compression off then on again
  - Fixed client background and Server settings issues
  - Fixed Server corrupting text on partial updates of Alpha8 textures
  - Fixed Server crash on textures larger than 16384 in width or height, now refused and logged
  - Fixed texture update regions being uploaded again on every new update
  - Fixed user textures and **Dear ImGui** textures replacing each other when sharing the same ID
  - Fixed Client using a full CPU core while the Server isn't reading
  - Fixed Server sometimes hanging or missing Client threads on exit
- **Samples**
  - Added *Sample SendFile*
  - Added *Sample LocalOverlay*, displaying local only content while connected
- **Misc**
  - Added Client and Server unit tests, run with *RunUnitTest.bat* (Windows only) and by the GitHub build actions

### Older
[Release Notes](https://github.com/sammyfreg/netImgui/wiki/Release-notes)

# Credits
- Sincere thanks to [Omar Cornut](https://github.com/ocornut/imgui/commits?author=ocornut) for the incredible work on **[Dear ImGui](https://github.com/ocornut/imgui)**.
- Support of image formats via [**stb_image.h**](https://github.com/nothings/stb/blob/master/stb_image.h) by Sean Barrett (public domain).
- Support of Solutions generation via [**Sharpmake**](https://github.com/ubisoft/Sharpmake) by Ubisoft (public domain).
- Support of Posix sockets thanks to [Aaron Lieberman](https://github.com/AaronLieberman).
- Support of json save file via [**nlohmann json**](https://github.com/nlohmann/json)

<p align="center"><img src="https://raw.githubusercontent.com/wiki/sammyfreg/netImgui/Web/img/netImguiLogo.png" width=128 height=128></p>