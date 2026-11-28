// The core's side of speech: the loader owns the Prism backend and its thread (loader/speech.cpp),
// so a reload of the core never restarts the screen reader connection.
#include "coreapi.h"
#include "speech.h"
#include "devserver.h"

void SpeechStart(const std::wstring&) {}

void Speak(const std::wstring& text, bool interrupt) {
    if (text.empty()) return;
    DevNoteSpoken(text);
    if (DevQuiet()) return;  // the dev server's quiet mode: kept for "said", not spoken
    if (const LoaderApi* api = CoreApi())
        if (api->speak) api->speak(text.c_str(), interrupt);
}
