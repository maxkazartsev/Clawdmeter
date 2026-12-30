#pragma once
#include <stdint.h>
#include <stddef.h>

// Sending a recorded question to the usage server and reading the answer
// (docs/voice.md). Implemented in the folder of a board with BOARD_HAS_VOICE,
// next to its Wi-Fi source. Called from the loop; the network runs on a task.

enum VoiceNetState : uint8_t {
    VOICE_NET_IDLE,       // nothing asked, or the last one was taken or cancelled
    VOICE_NET_SENDING,    // the recording is going out; `pcm` must stay
    VOICE_NET_THINKING,   // recognized: `heard` is set
    VOICE_NET_ANSWERED,   // `text` is the answer; its speech may still be coming
    VOICE_NET_FAILED,     // `text` says why
};

bool voice_net_wanted(void);    // Bluetooth is off and there is a server: the button is free for talking
bool voice_net_online(void);
void voice_net_tick(void);      // loop(): logs what the network task reports
// The button went down: connect already, so the question goes out at once.
// Does nothing while an earlier question winds up; voice_net_ask() connects then.
void voice_net_prepare(void);
// False while an earlier, cancelled question still winds up; try again.
// Packs the recording in place, so `pcm` is spent.
bool voice_net_ask(int16_t* pcm, uint32_t samples);
VoiceNetState voice_net_state(void);
// Each NUL-terminated into VOICE_TEXT_CAP bytes; "" when there is none yet.
void voice_net_heard(char* out, size_t cap);
void voice_net_text(char* out, size_t cap);
// The answer read aloud, as ADPCM (voice_audio.h) at 22.05 kHz: `have` bytes so
// far, growing until `complete`. Valid until the next voice_net_ask().
struct VoiceSpeech {
    const uint8_t* data;        // nullptr: no memory for it
    volatile uint32_t have;
    volatile bool complete;
};
const VoiceSpeech* voice_net_speech(void);
void voice_net_cancel(void);    // forget the question, or a finished one
// The task still reads `pcm`: don't record over it.
bool voice_net_uses_pcm(void);
