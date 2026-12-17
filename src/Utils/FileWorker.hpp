#pragma once

namespace Utils::FileWorker
{
	// Runs file writes on one background thread, in the order they were posted, so a slow or
	// busy disk never stalls the game's frame. Code that reads a file it may have written
	// calls Drain first.
	void Post(std::function<void()> task);

	// Waits until every task posted so far has run, at most timeout. Called from the worker
	// itself it returns at once. Returns false if the time ran out.
	bool Drain(std::chrono::milliseconds timeout = std::chrono::milliseconds::max());
}
