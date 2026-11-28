#pragma once
// Force-included into every core file of a dev build (build.ps1 /FI): the mod's key reads go through
// ModKeyState, which adds the keys a dev server "key" command holds. devserver.cpp calls the real
// GetAsyncKeyState as (GetAsyncKeyState)(vk).
#ifdef AOTR_DEV
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
SHORT ModKeyState(int vk);
#define GetAsyncKeyState(vk) ModKeyState(vk)
#endif
