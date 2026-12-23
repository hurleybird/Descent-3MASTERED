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
// A window that shows more than white: from the next frame on it is given ten bits a colour on the scale of ST 2084, in BT.2020
// colours, and the screen is told how bright its white and its brightest are, in nits. False where the window cannot have it, unless
// pretended: then all is done but the window's own part.
bool VK_SetHdr(bool on,float white,float peak,bool pretend);
bool VK_HdrIsOn();
// Of the programs linked while it stands: they are asked for ahead of need, and give way to whatever a draw may come to wait for.
void VK_LinkAhead(bool ahead);
// As the swap interval extension has them: 0 at once, 1 with the screen, -1 with the screen unless late.
int GLAD_API_PTR VK_SetSwapInterval(int interval);
int GLAD_API_PTR VK_SwapInterval();
#else
inline bool VK_Active() { return false; }
inline bool VK_HdrIsOn() { return false; }
inline void VK_LinkAhead(bool) {}
#endif
