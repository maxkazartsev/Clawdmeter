#pragma once
#include "../voice_net.h"

// Playing an answer through the speaker while it still arrives. Only boards
// with -DBOARD_HAS_VOICE=1 implement it (voice.h). It has a task of its own;
// a ding asked for meanwhile is dropped.

bool speech_hal_start(const VoiceSpeech* speech);   // false: no speaker, or it is busy
bool speech_hal_playing(void);
void speech_hal_stop(void);                         // at once; returns when it is quiet
