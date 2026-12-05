/*
 * Copyright (C) 2026 Summit contributors.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 */

#ifndef SpeechRecognitionShimHaiku_h
#define SpeechRecognitionShimHaiku_h

/*
 * The interface of libsummitspeech.so: the system's speech recogniser
 * (BSpeechRecognizer of the Neural Kit, libneural.so) behind plain C
 * functions.
 *
 * The engine does not link libneural: systems older than the kit have no
 * such library, and the engine has to start on them. It opens this library,
 * which does link the kit, when a page first asks for speech recognition
 * (SpeechRecognitionTaskHaiku.cpp); where the library or the kit is
 * missing, the page is told that the service is not available.
 *
 * A session is one SpeechRecognition.start(). Audio goes in as utterances:
 * the samples of one stretch of speech, then summit_speech_end_utterance().
 * Each utterance is one recording of the kit's recogniser; the next one can
 * be fed while the last one is still being recognised. Events come back on
 * a thread of the library's own; no function here waits for the model.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Changes when a structure or a function changes incompatibly. */
#define SUMMIT_SPEECH_API_VERSION 1

typedef struct summit_speech_session summit_speech_session;

enum {
	/* Let the kit pick the device (a GPU or NPU when it has one); without
	   it the model runs on the CPU, which is what was measured. */
	SUMMIT_SPEECH_ANY_DEVICE = 0x1
};

typedef struct summit_speech_config {
	/* sizeof(summit_speech_config) */
	uint32_t	size;
	uint32_t	flags;
	/* A BCP 47 language tag ("en-US"); NULL or "": the system's first
	   language when a model knows it, English otherwise. */
	const char*	language;
	/* The name of a model under neural/models of the data directories, or
	   the path of a model directory; NULL: one that knows the language. */
	const char*	model;
	/* How often, at most, speech that is not final yet is read for a
	   result that is not final, in microseconds; 0: never. */
	int64_t		interim_interval;
} summit_speech_config;

enum {
	SUMMIT_SPEECH_OK = 0,
	/* No speech model is installed. */
	SUMMIT_SPEECH_NO_MODEL = 1,
	/* No installed model knows the language. */
	SUMMIT_SPEECH_NO_LANGUAGE = 2,
	/* A model is there and did not load. */
	SUMMIT_SPEECH_MODEL_FAILED = 3,
	/* The recogniser refused the audio or failed on it. */
	SUMMIT_SPEECH_FAILED = 4,
	/* More audio is waiting than the machine can recognise in time. */
	SUMMIT_SPEECH_OVERRUN = 5,
	SUMMIT_SPEECH_BAD_ARGUMENT = 6
};

enum {
	/* The model is loaded: `text` is its name, `language` the language
	   that will be recognised. */
	SUMMIT_SPEECH_EVENT_READY = 1,
	/* Text of the utterance `utterance`. `final` 1: a phrase that stands.
	   `final` 0: the reading of everything after the last final phrase,
	   which replaces the reading before. */
	SUMMIT_SPEECH_EVENT_RESULT = 2,
	/* The utterance `utterance` is done with; `status` is 0, or a Haiku
	   status code when the recogniser failed on it. */
	SUMMIT_SPEECH_EVENT_UTTERANCE_DONE = 3,
	/* The session cannot go on: `error` is one of the codes above, `text`
	   says more for the log. No more events follow. */
	SUMMIT_SPEECH_EVENT_ERROR = 4
};

typedef struct summit_speech_event {
	uint32_t	type;
	int32_t		error;
	int32_t		status;
	/* Counts the utterances of the session from 0. */
	uint32_t	utterance;
	uint32_t	final;
	/* UTF-8; valid during the call. */
	const char*	text;
	const char*	language;
	/* The phrase's place in its utterance, in microseconds. */
	int64_t		start;
	int64_t		end;
} summit_speech_event;

/* Called on a thread of the library's, one call at a time for a session.
   It must return soon, and must not call the functions of this file. */
typedef void (*summit_speech_callback)(void* cookie, const summit_speech_event* event);

/* SUMMIT_SPEECH_API_VERSION of the library. */
int summit_speech_api_version(void);

/* Begins a session. The model is loaded on the library's thread (READY, or
   ERROR, follows); audio fed before that waits. NULL when there can be no
   session: `*error` is the reason, and `message` (when not NULL) gets a
   sentence for the log. */
summit_speech_session* summit_speech_create(const summit_speech_config* config,
	summit_speech_callback callback, void* cookie, int* error, char* message, size_t messageSize);

/* More audio of the utterance: `frames` samples of one channel, floats
   between -1 and 1, at `rate` per second. The first call after
   summit_speech_end_utterance() (or after create) begins an utterance.
   Returns SUMMIT_SPEECH_OK, or a code above (an ERROR event follows too). */
int summit_speech_feed(summit_speech_session* session, const float* samples, size_t frames, double rate);

/* The utterance is complete: its last phrases are recognised, then
   UTTERANCE_DONE is sent. Returns 1 when an utterance was open, 0 when there
   was nothing to finish (no event follows). */
int summit_speech_end_utterance(summit_speech_session* session);

/* Drops the audio that is waiting and the utterance in progress; no more
   results of them are sent. The session can be fed again. */
void summit_speech_cancel(summit_speech_session* session);

/* Ends the session. When it returns the callback is not running and will
   not be called again; the recogniser is given up on the library's thread,
   so this does not wait for the model either. */
void summit_speech_destroy(summit_speech_session* session);

#ifdef __cplusplus
}
#endif

#endif /* SpeechRecognitionShimHaiku_h */
