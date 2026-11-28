#pragma once
#include <functional>
#include <string>

// Development server (dev builds only, AOTR_DEV; release builds get empty functions): a socket on
// 127.0.0.1:27071, one command line in UTF-8 per connection, the answer in UTF-8, then the
// connection closes. tools\dev.py is the client. Built-in commands: help, ping, said, say, key,
// dump, reload; modules add their own with DevRegister.
void DevServerStart();
void DevServerStop();
// Handlers run on the mod's worker thread (DevPump), where the scanner and the tracer live; one that
// touches game objects uses RunOnGameThreadAndWait. onWorker false: on the server's own thread (for
// "key", which waits for the worker to read the keys it holds).
using DevHandler = std::function<std::wstring(const std::wstring& args)>;
void DevRegister(const std::string& name, const std::wstring& help, DevHandler handler, bool onWorker = true);
// Runs the queued commands; called by the worker's loop (main.cpp) every 20 ms.
void DevPump();
// Every spoken line passes here (speech.cpp), for "said" and "key".
void DevNoteSpoken(const std::wstring& text);
// True while a "key" command holds its keys: the mod loop counts the game as focused.
bool DevFakeFocus();
// True while the quiet command holds speech back (dev builds only).
bool DevQuiet();
