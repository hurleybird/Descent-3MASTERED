/*
* Descent 3MASTERED
*
* The Vulkan device, as the rest of the renderer sees it: it is started on a window in place of an OpenGL context, and from
* then on GLAD's table of calls leads to it. What stands behind it is in vk_local.h.
*/
#pragma once

#include "glad/gl.h"
#include <cstddef>

#if defined(D3_VULKAN)
// Starts Vulkan on the window (an HWND) and returns true, or leaves nothing behind and says why not.
bool VK_Start(void* window,char* why,size_t why_bytes);
void VK_Stop(bool for_good);                      // for good: the game ends, and what the driver is still making is not waited for
bool VK_Active();
GLADapiproc VK_Load(const char* name);
void VK_Present();
// As the swap interval extension has them: 0 at once, 1 with the screen, -1 with the screen unless late.
int GLAD_API_PTR VK_SetSwapInterval(int interval);
int GLAD_API_PTR VK_SwapInterval();
#else
inline bool VK_Active() { return false; }
#endif
