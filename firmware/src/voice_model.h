#pragma once
#include <stdint.h>
#include <stddef.h>

// Pure rules of the voice screen (native test_voice).

#define VOICE_TEXT_CAP 2400     // the server cuts an answer at 900 characters, Cyrillic takes two bytes

// One line of the server's reply (docs/voice.md): {"heard":…}, {"answer":…}
// or {"error":…}; blank lines only keep the connection alive.
enum VoiceLine { VOICE_LINE_NONE, VOICE_LINE_HEARD, VOICE_LINE_ANSWER, VOICE_LINE_ERROR };
VoiceLine voice_line_parse(const char* line, char* text, size_t cap);

// How long an answer stays up untouched: time to read it, twice over.
uint32_t voice_answer_ms(const char* text);

// Where questions go: the usage URL with its last path part, before any "?", replaced by
// "ask". False when it doesn't fit or isn't a URL.
bool voice_ask_url(const char* usage_url, char* out, size_t cap);

// Copy at most cap - 1 bytes without cutting a UTF-8 character in two.
void voice_copy(char* out, size_t cap, const char* in);
