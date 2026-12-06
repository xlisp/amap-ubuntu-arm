#ifndef GMAP_TTS_H
#define GMAP_TTS_H

#include <glib.h>

typedef struct TtsEngine TtsEngine;

TtsEngine *tts_new(void);
void tts_free(TtsEngine *t);
void tts_set_enabled(TtsEngine *t, gboolean enabled);
gboolean tts_is_enabled(TtsEngine *t);

/* 非阻塞中文语音播报(内部队列串行, 自动丢弃过旧堆积) */
void tts_speak(TtsEngine *t, const char *text);

#endif
