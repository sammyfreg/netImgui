#pragma once

//=================================================================================================
// UNIT TEST
//-------------------------------------------------------------------------------------------------
// Shared by 'ClientUnitTest' and 'ServerUnitTest'. No window and no user action needed.
// Use 'RunUnitTest.bat' to build and run both.
//
//	[Client|Server]UnitTest					: Run every tests. Exit code is 0 when it is safe to commit
//	[Client|Server]UnitTest [name]			: Run every tests with a name containing [name]
//	[Client|Server]UnitTest --run [name]	: Run 1 test directly in this process (convenient with a debugger)
//
// Each test runs in its own process, so 1 test crashing or hanging doesn't affect the others.
//
// ADDING A TEST:	Write a function, and add it to 'kTests' at the end of the program source file.
//					- REQUIRE:	Something needed by the test, but that isn't what is being tested
//					- CHECK:	What the test is really about
//					Test a behavior that must always be true, through the same path as a real program when
//					possible, instead of the details of 1 bug. When fixing a bug, first try to extend the
//					test already covering that feature. The description says what the test makes sure of.
//
// KNOWN BUGS:		A test for a bug not fixed yet is added with the way it is expected to fail.
//					That failure is reported, without failing the run. Once the bug is fixed, the run
//					fails until the test entry is changed to 'kExit_Success', so the bug stays covered.
//=================================================================================================
#include <chrono>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#if defined(_MSC_VER)
	#include <crtdbg.h>
#endif
#if !defined(_WIN32)
	#include <sys/wait.h>
#endif

namespace NetImguiTest
{

enum eExitCode : int
{
	kExit_Success	= 0,
	kExit_Check		= 1,	// A 'CHECK' failed
	kExit_Require	= 2,	// A 'REQUIRE' failed
	kExit_Assert	= 3,	// An assert was triggered
	kExit_Timeout	= 4,	// Test never completed
	kExit_Crash		= 5,	// Invalid memory access
};

enum eRunResult : int
{
	kRun_Success	= 0,
	kRun_Failure	= 1,
	kRun_NoTest		= 2,	// No test with a name matching the filter
};

struct Test
{
	const char*	mName;
	void		(*mFunction)();
	const char*	mDescription;	// Behavior that this test makes sure of
	eExitCode	mExpected;		// 'kExit_Success', or how the test fails until a known bug is fixed
};

constexpr int kTestTimeoutSec = 30;

// Optional function called before leaving a test, successful or not
static void (*gpTestCleanup)() = nullptr;

[[noreturn]] inline void TestExit(eExitCode exitCode)
{
	if( gpTestCleanup ){
		gpTestCleanup();
	}
	fflush(stdout);
	fflush(stderr);
	_Exit(exitCode); // Not 'exit()', communication threads might still be running
}

#define TEST_VERIFY(CONDITION, EXITCODE, LABEL)											\
	do {																				\
		if( !(CONDITION) ){																\
			printf("         %s failed (line %i): %s\n", LABEL, __LINE__, #CONDITION);	\
			NetImguiTest::TestExit(EXITCODE);											\
		}																				\
	} while(false)
#define REQUIRE(CONDITION)	TEST_VERIFY(CONDITION, NetImguiTest::kExit_Require, "REQUIRE")
#define CHECK(CONDITION)	TEST_VERIFY(CONDITION, NetImguiTest::kExit_Check, "CHECK")

//=================================================================================================
// Keep calling 'condition' until it returns true. Returns false on timeout
//=================================================================================================
template <typename TCondition>
bool WaitUntil(TCondition condition, int timeoutMs = 5000)
{
	const auto timeoutTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	while( !condition() )
	{
		if( std::chrono::steady_clock::now() >= timeoutTime ){
			return false;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(250));
	}
	return true;
}

//=================================================================================================
// Run 1 test in this process
//=================================================================================================
template <size_t TCount>
int RunTest(const Test (&tests)[TCount], const char* name)
{
	// Report problems in the console, instead of waiting on a dialog box
#if defined(_MSC_VER)
	_set_error_mode(_OUT_TO_STDERR);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#if defined(_MSC_VER) && defined(_DEBUG) // These functions do nothing in Release
	for(int reportType : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}){
		_CrtSetReportMode(reportType, _CRTDBG_MODE_FILE);
		_CrtSetReportFile(reportType, _CRTDBG_FILE_STDERR);
	}
#endif
#if defined(_WIN32)
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
	SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* pException)->LONG
	{
		printf("         Crashed with exception 0x%08X\n", static_cast<unsigned int>(pException->ExceptionRecord->ExceptionCode));
		TestExit(kExit_Crash);
	});
#else
	signal(SIGSEGV, [](int){ TestExit(kExit_Crash); });
#endif
	signal(SIGABRT, [](int){ TestExit(kExit_Assert); });

	for(const Test& test : tests)
	{
		if( strcmp(test.mName, name) == 0 )
		{
			std::thread([]()
			{
				std::this_thread::sleep_for(std::chrono::seconds(kTestTimeoutSec));
				printf("         Still not done after %i seconds\n", kTestTimeoutSec);
				TestExit(kExit_Timeout);
			}).detach();
			test.mFunction();
			TestExit(kExit_Success);
		}
	}
	printf("Unknown test: %s\n", name);
	return kExit_Require;
}

//=================================================================================================
// Run every tests matching the filter, each one in a new process
//=================================================================================================
template <size_t TCount>
int RunAllTests(const Test (&tests)[TCount], const char* programPath, const char* filter)
{
	int countPassed(0), countKnown(0), countFailed(0);
	for(const Test& test : tests)
	{
		if( strstr(test.mName, filter) == nullptr ){
			continue;
		}

		std::string command = std::string("\"") + programPath + "\" --run " + test.mName;
	#if defined(_WIN32)
		command				= "\"" + command + "\""; // 'cmd.exe' removes the first and last quotes
	#endif
		printf("[ RUN  ] %s: %s\n", test.mName, test.mDescription);
		fflush(stdout);
		const int result	= system(command.c_str());
	#if defined(_WIN32)
		const int exitCode	= result;
	#else
		const int exitCode	= WIFEXITED(result) ? WEXITSTATUS(result) : -1;
	#endif

		if( exitCode == kExit_Success && test.mExpected == kExit_Success ){
			printf("[  OK  ] %s\n", test.mName);
			countPassed++;
		}
		else if( exitCode == kExit_Success ){
			printf("[ FAIL ] %s: Known bug seems fixed. Change this test to 'kExit_Success' in 'kTests'\n", test.mName);
			countFailed++;
		}
		else if( exitCode == test.mExpected ){
			printf("[KNOWN ] %s: Bug not fixed yet\n", test.mName);
			countKnown++;
		}
		else{
			printf("[ FAIL ] %s: Exit code %i\n", test.mName, exitCode);
			countFailed++;
		}
	}

	if( countPassed + countKnown + countFailed == 0 ){
		printf("No test with a name containing '%s'\n", filter);
		return kRun_NoTest;
	}
	printf("--------------------------------------------------------------------------------\n");
	printf("%i passed, %i known bugs, %i failed\n", countPassed, countKnown, countFailed);
	return countFailed == 0 ? kRun_Success : kRun_Failure;
}

template <size_t TCount>
int UnitTestMain(int argc, char** argv, const Test (&tests)[TCount])
{
	if( argc == 3 && strcmp(argv[1], "--run") == 0 ){
		return RunTest(tests, argv[2]);
	}
	return RunAllTests(tests, argv[0], argc > 1 ? argv[1] : "");
}

} // namespace NetImguiTest
