/*
* Descent 3MASTERED
*
* Prototype GL thread. See RenderThread.h.
*/
#include "RenderThread.h"
#include "IRenderer.h"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

void AutomatedCaptureLog(const char* format, ...);

namespace {
struct State {
	IRenderer* renderer = nullptr;
	std::thread worker;
	std::thread::id game_thread, worker_thread;
	std::mutex mutex;
	std::condition_variable wake_worker, wake_game;
	// Guarded by mutex.
	std::vector<std::function<void()>> submitted;
	// Executed work is returned to the game thread for destruction: published
	// frames and prepared views recycle their storage only on their own thread.
	std::vector<std::function<void()>> retired;
	bool busy = false;             // worker is executing a submitted frame
	bool worker_owns_context = false;
	bool release_requested = false;
	bool quit = false;
	std::exception_ptr failure;
	// Game thread only.
	std::vector<std::function<void()>> building;
	// Diagnostics.
	unsigned long long frames = 0, stalls = 0, deferred = 0;
	struct Stall { const char* caller; unsigned long long count; };
	std::vector<Stall> stall_callers;
};
State* state = nullptr;
std::atomic<bool> active{false};

void workerMain(State* s) {
	std::unique_lock<std::mutex> lock(s->mutex);
	for (;;) {
		s->wake_worker.wait(lock,[&] { return s->quit || s->release_requested || !s->submitted.empty(); });
		if (!s->submitted.empty()) {
			auto frame = std::move(s->submitted);
			s->submitted.clear();
			s->busy = true;
			const bool acquire = !s->worker_owns_context;
			s->worker_owns_context = true;
			lock.unlock();
			if (acquire) s->renderer->ThreadMakeCurrent(true);
			std::exception_ptr failure;
			try {
				for (auto& work : frame) work();
			} catch (...) {
				failure = std::current_exception();
			}
			lock.lock();
			if (s->retired.empty()) s->retired.swap(frame);
			else for (auto& work : frame) s->retired.push_back(std::move(work));
			if (failure && !s->failure) s->failure = failure;
			s->busy = false;
			s->wake_game.notify_all();
			continue;
		}
		if (s->release_requested) {
			if (s->worker_owns_context) {
				lock.unlock();
				s->renderer->ThreadMakeCurrent(false);
				lock.lock();
				s->worker_owns_context = false;
			}
			s->release_requested = false;
			s->wake_game.notify_all();
			continue;
		}
		if (s->quit) return;
	}
}

void rethrow(State* s,std::unique_lock<std::mutex>& lock) {
	if (!s->failure) return;
	auto failure = s->failure;
	s->failure = nullptr;
	lock.unlock();
	std::rethrow_exception(failure);
}

// Game thread, lock held: hand the frame being built to the worker.
void submitLocked(State* s,std::unique_lock<std::mutex>& lock,bool main_owns_context) {
	s->wake_game.wait(lock,[&] { return !s->busy && s->submitted.empty(); });
	rethrow(s,lock);
	if (s->building.empty()) return;
	if (main_owns_context) {
		lock.unlock();
		s->renderer->ThreadMakeCurrent(false);
		lock.lock();
	}
	s->submitted.swap(s->building);
	s->wake_worker.notify_one();
	// building now holds the previous submission's (empty) storage; reuse it
	// after destroying the retired closures here, on the publishing thread.
	std::vector<std::function<void()>> retired;
	retired.swap(s->retired);
	lock.unlock();
	retired.clear();
	s->building.clear();
	lock.lock();
}

// Whether the game thread currently holds the context. Game thread only.
bool game_owns_context = true;
}

void RenderThread_Start(IRenderer* renderer) {
	if (state || !renderer) return;
	state = new State;
	state->renderer = renderer;
	state->game_thread = std::this_thread::get_id();
	game_owns_context = true;
	state->worker = std::thread(workerMain,state);
	state->worker_thread = state->worker.get_id();
	active.store(true);
}

void RenderThread_Stop() {
	if (!state) return;
	RenderThread_AcquireForCaller("RenderThread_Stop");
	{
		std::lock_guard<std::mutex> lock(state->mutex);
		state->quit = true;
	}
	state->wake_worker.notify_one();
	state->worker.join();
	active.store(false);
	AutomatedCaptureLog("render thread frames=%llu deferred_calls=%llu synchronous_stalls=%llu",
		state->frames,state->deferred,state->stalls);
	for (const auto& stall : state->stall_callers)
		AutomatedCaptureLog("render thread stall caller=%s count=%llu",stall.caller,stall.count);
	delete state;
	state = nullptr;
}

bool RenderThread_GameThreadSynchronized() { return !state || (game_owns_context && state->building.empty()); }

bool RenderThread_Active() { return active.load(std::memory_order_relaxed); }

bool RenderThread_Deferring() {
	return active.load(std::memory_order_relaxed) && std::this_thread::get_id() == state->game_thread;
}

void RenderThread_Defer(std::function<void()> work) {
	state->building.push_back(std::move(work));
	++state->deferred;
}

void RenderThread_SubmitFrame() {
	std::unique_lock<std::mutex> lock(state->mutex);
	const bool owned = game_owns_context;
	if (!state->building.empty()) game_owns_context = false;
	submitLocked(state,lock,owned);
	++state->frames;
}

void RenderThread_AcquireForCaller(const char* caller) {
	if (!active.load(std::memory_order_relaxed)) return;
	State* s = state;
	if (std::this_thread::get_id() != s->game_thread) return; // the worker (or another thread) proceeds
	if (game_owns_context && s->building.empty()) return;
	// Synchronous fallback: run everything recorded so far, then take the context.
	++s->stalls;
	bool found = false;
	for (auto& stall : s->stall_callers) if (stall.caller == caller || !std::strcmp(stall.caller,caller)) { ++stall.count; found = true; break; }
	if (!found && s->stall_callers.size() < 64) s->stall_callers.push_back({caller,1});
	std::unique_lock<std::mutex> lock(s->mutex);
	const bool owned = game_owns_context;
	if (!s->building.empty()) game_owns_context = false;
	submitLocked(s,lock,owned);
	if (!lock.owns_lock()) lock.lock();
	s->wake_game.wait(lock,[&] { return !s->busy && s->submitted.empty(); });
	if (!game_owns_context) {
		s->release_requested = true;
		s->wake_worker.notify_one();
		s->wake_game.wait(lock,[&] { return !s->release_requested; });
		lock.unlock();
		s->renderer->ThreadMakeCurrent(true);
		game_owns_context = true;
		lock.lock();
	}
	rethrow(s,lock);
}
