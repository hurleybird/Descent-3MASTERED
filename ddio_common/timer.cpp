/*
* Descent 3MASTERED
* Copyright (C) 2024 SaladBadger
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <chrono>
#include "ddio.h"

#ifdef WIN32
#include <Windows.h>
#include <timeapi.h>

TIMECAPS tc;
#endif

static std::chrono::steady_clock::duration basetick;

bool timer_Init(int preemptive, bool force_lores)
{
	basetick = std::chrono::steady_clock::now().time_since_epoch();
#ifdef WIN32
	//Wait, does this actually effect the QueryPerformanceCounter wrapped steady_clock?
	if (timeGetDevCaps(&tc, sizeof(tc)) == TIMERR_NOERROR)
		timeBeginPeriod(tc.wPeriodMin);
	else
	{
		tc.wPeriodMin = 1;
		timeBeginPeriod(1);
	}
#endif

	return true;
}

void timer_Close()
{
#ifdef WIN32
	timeEndPeriod(tc.wPeriodMin);
#endif
}

//	returns time in seconds
float timer_GetTime()
{
	return (float)timer_GetTime64();
}

double timer_GetTime64()
{
	auto time = std::chrono::steady_clock::now().time_since_epoch() - basetick;
	return (static_cast<longlong>(std::chrono::duration_cast<std::chrono::microseconds>(time).count()) / 1000000.0);
}

void timer_Wait(double seconds)
{
	const auto until = std::chrono::steady_clock::now() +
		std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
#ifdef WIN32
	// Windows' fine timer is late by less than 0.75 ms 999 times in 1000 on a busy computer, Sleep by up to 1.6.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
	static thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	const double awake = timer ? 0.0008 : 0.002;
	if (seconds > awake)
	{
		LARGE_INTEGER due;
		due.QuadPart = -static_cast<LONGLONG>((seconds - awake) * 1.0e7);
		if (!timer || !SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer, INFINITE) != WAIT_OBJECT_0)
			Sleep(static_cast<DWORD>((seconds > 0.002 ? seconds - 0.002 : 0.0) * 1000.0));
	}
	while (std::chrono::steady_clock::now() < until)
		YieldProcessor();
#else
	if (seconds > 0.002)
		std::this_thread::sleep_for(std::chrono::duration<double>(seconds - 0.002));
	while (std::chrono::steady_clock::now() < until) {}
#endif
}

bool timer_GetThreadCycles(unsigned long long& cycles)
{
    cycles = 0;
#ifdef WIN32
    ULONG64 value = 0;
    if (!QueryThreadCycleTime(GetCurrentThread(), &value)) return false;
    cycles = value;
    return true;
#else
    return false;
#endif
}

//returns time in milliseconds
longlong timer_GetMSTime()
{
	auto time = std::chrono::steady_clock::now().time_since_epoch() - basetick;
	return static_cast<longlong>(std::chrono::duration_cast<std::chrono::milliseconds>(time).count());
}
