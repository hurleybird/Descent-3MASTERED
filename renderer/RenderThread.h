/*
* Descent 3MASTERED
*
* Prototype: execute renderer work on a dedicated OpenGL thread.
*
* The game thread keeps its existing call order. Selected renderer entry points
* are recorded as closures over immutable/owned data and handed to the GL
* thread one whole frame at a time, so the two threads never work on the same
* published frame. Every other renderer call first drains that work and takes
* the context back ("synchronous fallback"): correct, but it serializes.
*/
#pragma once

#include <functional>

class IRenderer;

// Opt-in. Starts the worker; the calling thread becomes the "game thread" and
// currently owns the GL context.
void RenderThread_Start(IRenderer* renderer);
// Drains outstanding work, returns the context to the caller and joins.
void RenderThread_Stop();

bool RenderThread_Active();
// True when deferral applies to the calling thread (active, and not the worker).
bool RenderThread_Deferring();

// True when nothing is deferred or executing and the game thread holds the
// context, i.e. renderer state can be read directly without a stall.
bool RenderThread_GameThreadSynchronized();

// Record work for the frame being built. Game thread only.
void RenderThread_Defer(std::function<void()> work);
// Hand the recorded frame to the worker. Blocks while the previous frame is
// still executing, so the game thread is at most one frame ahead.
void RenderThread_SubmitFrame();

// Called before any non-deferred renderer call. No-op on the worker or when the
// game thread already owns the context.
void RenderThread_AcquireForCaller(const char* caller);
