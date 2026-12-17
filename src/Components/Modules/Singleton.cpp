#include "STDInclude.hpp"

#include "Singleton.hpp"
#include "ConnectProtocol.hpp"
#include "Console.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Flags.hpp"

namespace Components
{
	HANDLE Singleton::mutex = nullptr;
	bool Singleton::isFirstInstance = true;

	bool Singleton::IsFirstInstance()
	{
		return isFirstInstance;
	}

	Singleton::Singleton()
	{
		if (Flags::HasFlag("version"))
		{
			printf("%s", "Call of Duty: Zombie Warfare 3 (built " __DATE__ " " __TIME__ ")\n");
			ExitProcess(EXIT_SUCCESS);
		}

		Console::FreeNativeConsole();

		if (Dedicated::IsEnabled())
		{
			return;
		}

		mutex = CreateMutexA(nullptr, FALSE, "zw3_mutex");
		isFirstInstance = mutex != nullptr && GetLastError() != ERROR_ALREADY_EXISTS;

		// An instance that was just closed or killed keeps the mutex for a few seconds while
		// the graphics driver tears it down (with RTX Remix more than two). Restarting then
		// asked "start another instance?", and a yes ran two renderers on the GPU at once.
		// Give a leaving instance that time before treating this one as the second.
		for (int i = 0; i < 40 && !isFirstInstance && mutex; ++i)
		{
			CloseHandle(mutex);
			Sleep(200);
			mutex = CreateMutexA(nullptr, FALSE, "zw3_mutex");
			isFirstInstance = mutex != nullptr && GetLastError() != ERROR_ALREADY_EXISTS;
		}

		if (isFirstInstance || ConnectProtocol::Used())
		{
			return;
		}

		// The constructor runs under the DLL loader lock. A modal dialog can
		// deadlock with accessibility hooks that need to start another thread.
		Events::OnClientInit([]
		{
			if (MessageBoxA(nullptr, "Do you want to start another instance?\nNot all features will be available!", "Game already running",
				MB_ICONEXCLAMATION | MB_YESNO) == IDNO)
			{
				ExitProcess(EXIT_SUCCESS);
			}
		});
	}
}
