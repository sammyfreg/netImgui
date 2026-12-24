This folder contains files needed to generate the various NetImgui projects.

User can safely ignore its content; only "GenerateProject.bat" needs calling, or "GenerateProject.sh" on macOS.

To test a change before committing it, call "RunUnitTest.bat" at the root of the depot (Windows only). It generates the projects, then builds and runs the automated tests found in "Code\UnitTest": "ClientUnitTest" (real client with a fake server) and "ServerUnitTest" (real server with a fake client, and a few tests with the real client).

Optionally, "GenerateCompatibilityTest.bat" can be called to get older versions of Dear ImGui and test compatibility of NetImgui against all of them.
