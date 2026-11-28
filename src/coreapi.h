#pragma once
#include "loader_api.h"

// The loader's interface for the core (set by CoreStart, main.cpp). Null only before CoreStart.
const LoaderApi* CoreApi();
CoreCallbacks* CoreHooks();
// True once CoreStop was called: long loops of the core end.
bool CoreStopping();
