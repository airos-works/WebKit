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

// libsummitspeech.so (Summit #159): see SpeechRecognitionShimHaiku.h. This
// file is not part of the engine's libraries; it is built on its own, only
// where the system has the Neural Kit's speech recogniser, and links
// libneural.so. It uses the system's API alone, nothing of WebKit.
//
// A session has a BLooper: the model is loaded on its thread, and the
// recogniser's messages arrive there. One recogniser stays loaded for a while
// after its session (a page that dictates starts one recognition after the
// other, and loading the model reads 150 MB).

#include "SpeechRecognitionShimHaiku.h"

#include <Handler.h>
#include <LocaleRoster.h>
#include <Looper.h>
#include <MediaDefs.h>
#include <Message.h>
#include <Messenger.h>
#include <OS.h>
#include <Path.h>
#include <String.h>
#include <StringList.h>
#include <neural/NeuralDefs.h>
#include <neural/SpeechRecognizer.h>

#include <ctype.h>
#include <deque>
#include <new>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

namespace {

const uint32 kMessageLoad = 'ssLd';
const uint32 kMessageQuit = 'ssQt';

// Audio that may wait for the model (while it loads, or while the utterance
// before is recognised).
const double kMaximumQueuedSeconds = 120;

// How long a recogniser stays loaded after its session.
const bigtime_t kDefaultKeepLoaded = 5 * 60 * 1000000LL;

bool
trace_enabled()
{
	static int enabled = -1;
	if (enabled < 0) {
		const char* value = getenv("SUMMIT_RECOGNITION_TRACE");
		enabled = value != NULL && value[0] != '\0' && strcmp(value, "0") != 0;
	}
	return enabled == 1;
}


#define TRACE(format...) \
	do { \
		if (trace_enabled()) { \
			fprintf(stderr, "Summit speech recognition (shim): " format); \
			fputc('\n', stderr); \
		} \
	} while (0)
#define LOG(format...) \
	do { \
		fprintf(stderr, "Summit speech recognition: " format); \
		fputc('\n', stderr); \
	} while (0)


class AutoLock {
public:
	AutoLock(pthread_mutex_t& lock)
		:
		fLock(lock)
	{
		pthread_mutex_lock(&fLock);
	}

	~AutoLock()
	{
		pthread_mutex_unlock(&fLock);
	}

private:
	pthread_mutex_t&	fLock;
};


// #pragma mark - the recogniser that stays loaded


pthread_mutex_t sCacheLock = PTHREAD_MUTEX_INITIALIZER;
BSpeechRecognizer* sCachedRecognizer = NULL;
char sCachedModel[B_PATH_NAME_LENGTH];
uint32 sCachedFlags = 0;
int32 sCacheGeneration = 0;


bigtime_t
keep_loaded_time()
{
	const char* value = getenv("SUMMIT_RECOGNITION_KEEP_MODEL");
	if (value != NULL && value[0] != '\0')
		return (bigtime_t)atoll(value) * 1000000LL;
	return kDefaultKeepLoaded;
}


BSpeechRecognizer*
take_cached_recognizer(const char* model, uint32 flags)
{
	AutoLock locker(sCacheLock);
	if (sCachedRecognizer == NULL || sCachedFlags != flags
		|| strcmp(sCachedModel, model) != 0) {
		return NULL;
	}
	BSpeechRecognizer* recognizer = sCachedRecognizer;
	sCachedRecognizer = NULL;
	sCacheGeneration++;
	return recognizer;
}


status_t
cache_janitor(void* data)
{
	int32 generation = (int32)(addr_t)data;
	snooze(keep_loaded_time());

	BSpeechRecognizer* recognizer = NULL;
	{
		AutoLock locker(sCacheLock);
		if (generation == sCacheGeneration) {
			recognizer = sCachedRecognizer;
			sCachedRecognizer = NULL;
			sCacheGeneration++;
		}
	}
	if (recognizer != NULL) {
		TRACE("the model was not used for a while: unloaded");
		delete recognizer;
	}
	return B_OK;
}


/*!	Takes the recogniser of a session that is over: kept for the next
	session when none is kept yet and it may be, deleted otherwise. On the
	session's thread (deleting waits for the step the model is in). */
void
give_back_recognizer(BSpeechRecognizer* recognizer, const char* model,
	uint32 flags)
{
	recognizer->Cancel();
	recognizer->SetTarget(BMessenger());

	bigtime_t keep = keep_loaded_time();
	if (keep > 0) {
		AutoLock locker(sCacheLock);
		if (sCachedRecognizer == NULL) {
			sCachedRecognizer = recognizer;
			strlcpy(sCachedModel, model, sizeof(sCachedModel));
			sCachedFlags = flags;
			int32 generation = ++sCacheGeneration;
			thread_id thread = spawn_thread(&cache_janitor,
				"Summit speech model", B_LOW_PRIORITY,
				(void*)(addr_t)generation);
			if (thread >= 0)
				resume_thread(thread);
			return;
		}
	}
	delete recognizer;
}


// #pragma mark - languages and models


/*!	"en-US" -> "en": the language of a BCP 47 tag as the models name it. */
BString
language_code(const char* tag)
{
	BString code;
	for (const char* c = tag; *c != '\0' && *c != '-' && *c != '_'; c++)
		code << (char)tolower((unsigned char)*c);

	// names browsers and systems use for languages the models call otherwise
	static const struct {
		const char* from;
		const char* to;
	} kAliases[] = {
		{ "cmn", "zh" }, { "nb", "no" }, { "nn", "no" }, { "fil", "tl" },
		{ "iw", "he" }, { "in", "id" }, { "ji", "yi" }
	};
	for (size_t i = 0; i < sizeof(kAliases) / sizeof(kAliases[0]); i++) {
		if (code == kAliases[i].from)
			return kAliases[i].to;
	}
	return code;
}


BString
system_language()
{
	BMessage languages;
	if (BLocaleRoster::Default()->GetPreferredLanguages(&languages) == B_OK) {
		const char* first;
		if (languages.FindString("language", &first) == B_OK)
			return language_code(first);
	}
	return "en";
}


bool
is_english_only(const BString& model)
{
	// Whisper's names: "tiny.en" knows English, "tiny" many languages.
	return model.EndsWith(".en");
}


/*!	The installed models worth loading for a language, best first: for
	English the ones made for English alone, then the others; for another
	language only those that know several. */
void
models_for_language(const BStringList& installed, const BString& language,
	BStringList& candidates)
{
	candidates.MakeEmpty();
	bool english = language == "en";
	if (english) {
		for (int32 i = 0; i < installed.CountStrings(); i++) {
			if (is_english_only(installed.StringAt(i)))
				candidates.Add(installed.StringAt(i));
		}
	}
	for (int32 i = 0; i < installed.CountStrings(); i++) {
		if (!is_english_only(installed.StringAt(i)))
			candidates.Add(installed.StringAt(i));
	}
}


// #pragma mark - Session


struct QueuedUtterance {
	std::vector<float>	samples;
	double				rate;
	uint32				index;
	bool				ended;
};


class Session : public BHandler {
public:
								Session(summit_speech_callback callback,
									void* cookie);
	virtual						~Session();

			int					Init(const summit_speech_config* config,
									char* message, size_t messageSize);

			int					Feed(const float* samples, size_t frames,
									double rate);
			int					EndUtterance();
			void				Cancel();
			void				Destroy();

	virtual	void				MessageReceived(BMessage* message);

private:
			void				_Load();
			status_t			_LoadModel(const BString& model,
									const BString& language,
									BString& details, bool& languageMissing);
			void				_Quit();
			void				_ResultReceived(BMessage* message);
			void				_RecordingFinished(BMessage* message);

			status_t			_StartRecording(double rate, uint32 index);
			int					_FeedRecognizer(const float* samples,
									size_t frames);
			void				_Pump();
			void				_Fail(int error, const char* text);
			void				_Notify(const summit_speech_event& event);

private:
			summit_speech_callback fCallback;
			void*				fCookie;
			// held while the callback runs
			pthread_mutex_t		fCallbackLock;
			bool				fClosed;

			BLooper*			fLooper;

			// set by Init(), then read on the looper's thread only
			BStringList			fLanguages;
			BStringList			fInstalled;
			BString				fForcedModel;
			uint32				fFlags;
			bigtime_t			fInterimInterval;

			// everything below is guarded by fLock
			pthread_mutex_t		fLock;
			BSpeechRecognizer*	fRecognizer;
			BString				fModel;
			int					fError;
			// a recording of the recogniser is open (Start() was called,
			// B_SPEECH_FINISHED did not arrive)
			bool				fRecording;
			// ... and Finish() was called
			bool				fFinishing;
			int32				fToken;
			double				fRate;
			uint32				fRecordingUtterance;
			uint32				fNextUtterance;
			std::deque<QueuedUtterance> fQueue;
};


Session::Session(summit_speech_callback callback, void* cookie)
	:
	BHandler("Summit speech session"),
	fCallback(callback),
	fCookie(cookie),
	fClosed(false),
	fLooper(NULL),
	fFlags(0),
	fInterimInterval(0),
	fRecognizer(NULL),
	fError(SUMMIT_SPEECH_OK),
	fRecording(false),
	fFinishing(false),
	fToken(0),
	fRate(0),
	fRecordingUtterance(0),
	fNextUtterance(0)
{
	pthread_mutex_init(&fCallbackLock, NULL);
	pthread_mutex_init(&fLock, NULL);
}


Session::~Session()
{
	pthread_mutex_destroy(&fLock);
	pthread_mutex_destroy(&fCallbackLock);
}


/*!	What can be told without loading a model: whether one is installed, and
	whether one of them could know the language. Then the looper is started
	and loads the model. */
int
Session::Init(const summit_speech_config* config, char* message,
	size_t messageSize)
{
	fFlags = (config->flags & SUMMIT_SPEECH_ANY_DEVICE) != 0
		? 0 : B_NEURAL_CPU_ONLY;
	fInterimInterval = config->interim_interval > 0
		? config->interim_interval : 0;

	bool languageGiven = config->language != NULL
		&& config->language[0] != '\0';
	if (languageGiven) {
		fLanguages.Add(language_code(config->language));
	} else {
		fLanguages.Add(system_language());
		if (!fLanguages.HasString("en"))
			fLanguages.Add("en");
	}

	if (config->model != NULL && config->model[0] != '\0') {
		BPath directory;
		if (BSpeechRecognizer::FindModel(config->model, &directory) != B_OK) {
			snprintf(message, messageSize, "the speech model \"%s\" is not "
				"installed", config->model);
			return SUMMIT_SPEECH_NO_MODEL;
		}
		fForcedModel = config->model;
	} else {
		BSpeechRecognizer::GetModels(&fInstalled);
		if (fInstalled.IsEmpty()) {
			snprintf(message, messageSize, "no speech model is installed "
				"(a directory with a speech.conf under neural/models of the "
				"data directories, such as "
				"/boot/system/non-packaged/data/neural/models/"
				"whisper-tiny.en)");
			return SUMMIT_SPEECH_NO_MODEL;
		}
		bool any = false;
		for (int32 i = 0; i < fLanguages.CountStrings() && !any; i++) {
			BStringList candidates;
			models_for_language(fInstalled, fLanguages.StringAt(i),
				candidates);
			any = !candidates.IsEmpty();
		}
		if (!any) {
			snprintf(message, messageSize, "no installed speech model knows "
				"the language \"%s\" (installed: %s)",
				fLanguages.StringAt(0).String(),
				fInstalled.Join(", ").String());
			return SUMMIT_SPEECH_NO_LANGUAGE;
		}
	}

	fLooper = new(std::nothrow) BLooper("Summit speech recognition");
	if (fLooper == NULL) {
		snprintf(message, messageSize, "out of memory");
		return SUMMIT_SPEECH_FAILED;
	}
	fLooper->AddHandler(this);
	if (fLooper->Run() < 0) {
		fLooper->RemoveHandler(this);
		// never ran: deleted as an object, not quit as a thread
		delete fLooper;
		fLooper = NULL;
		snprintf(message, messageSize, "no thread for the recogniser");
		return SUMMIT_SPEECH_FAILED;
	}
	fLooper->PostMessage(kMessageLoad, this);
	return SUMMIT_SPEECH_OK;
}


int
Session::Feed(const float* samples, size_t frames, double rate)
{
	if (samples == NULL || rate <= 0)
		return SUMMIT_SPEECH_BAD_ARGUMENT;
	if (frames == 0)
		return SUMMIT_SPEECH_OK;

	int error = SUMMIT_SPEECH_OK;
	{
		AutoLock locker(fLock);
		if (fError != SUMMIT_SPEECH_OK)
			return fError;

		bool queueEmpty = fQueue.empty();
		if (fRecognizer != NULL && queueEmpty && fRecording && !fFinishing
			&& rate == fRate) {
			// the utterance that is being recorded
			error = _FeedRecognizer(samples, frames);
		} else if (fRecognizer != NULL && queueEmpty && !fRecording) {
			// nothing is going on: a new utterance, at once
			if (_StartRecording(rate, fNextUtterance++) == B_OK)
				error = _FeedRecognizer(samples, frames);
			else
				error = SUMMIT_SPEECH_FAILED;
		} else {
			// The model is loading, the utterance before is being
			// recognised, or the rate changed: this audio waits.
			if (fRecognizer != NULL && queueEmpty && fRecording && !fFinishing) {
				// another rate is another recording
				fRecognizer->Finish();
				fFinishing = true;
			}
			if (queueEmpty || fQueue.back().ended
				|| fQueue.back().rate != rate) {
				if (!queueEmpty)
					fQueue.back().ended = true;
				QueuedUtterance utterance;
				utterance.rate = rate;
				utterance.index = fNextUtterance++;
				utterance.ended = false;
				fQueue.push_back(utterance);
			}
			double queued = 0;
			for (size_t i = 0; i < fQueue.size(); i++)
				queued += fQueue[i].samples.size() / fQueue[i].rate;
			if (queued + frames / rate > kMaximumQueuedSeconds)
				error = SUMMIT_SPEECH_OVERRUN;
			else {
				std::vector<float>& queue = fQueue.back().samples;
				queue.insert(queue.end(), samples, samples + frames);
			}
		}
		if (error != SUMMIT_SPEECH_OK)
			fError = error;
	}

	if (error != SUMMIT_SPEECH_OK) {
		_Fail(error, error == SUMMIT_SPEECH_OVERRUN
			? "more audio is waiting than the recogniser can take"
			: "the recogniser did not take the audio");
	}
	return error;
}


int
Session::EndUtterance()
{
	AutoLock locker(fLock);
	if (fError != SUMMIT_SPEECH_OK)
		return 0;
	if (!fQueue.empty()) {
		if (fQueue.back().ended)
			return 0;
		fQueue.back().ended = true;
		return 1;
	}
	if (fRecognizer != NULL && fRecording && !fFinishing) {
		fRecognizer->Finish();
		fFinishing = true;
		return 1;
	}
	return 0;
}


void
Session::Cancel()
{
	AutoLock locker(fLock);
	fQueue.clear();
	if (fRecognizer != NULL && fRecording)
		fRecognizer->Cancel();
	fRecording = false;
	fFinishing = false;
}


void
Session::Destroy()
{
	{
		AutoLock locker(fCallbackLock);
		fClosed = true;
	}
	// The rest on the looper's thread, which may be loading the model or
	// may have to wait for it to give up the recogniser.
	fLooper->PostMessage(kMessageQuit, this);
}


void
Session::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMessageLoad:
			_Load();
			break;

		case kMessageQuit:
			_Quit();
			// not reached: the looper's thread is gone
			break;

		case B_SPEECH_RESULT:
			_ResultReceived(message);
			break;

		case B_SPEECH_FINISHED:
			_RecordingFinished(message);
			break;

		default:
			BHandler::MessageReceived(message);
			break;
	}
}


status_t
Session::_LoadModel(const BString& model, const BString& language,
	BString& details, bool& languageMissing)
{
	bigtime_t start = system_time();
	bool cached = true;
	BSpeechRecognizer* recognizer = take_cached_recognizer(model.String(),
		fFlags);
	if (recognizer == NULL) {
		cached = false;
		recognizer = new(std::nothrow) BSpeechRecognizer();
		if (recognizer == NULL)
			return B_NO_MEMORY;
		status_t status = recognizer->SetTo(model.String(), fFlags);
		if (status != B_OK) {
			details.SetToFormat("%s: %s (%s)", model.String(),
				strerror(status), recognizer->ErrorDetails());
			delete recognizer;
			return status;
		}
	}

	BStringList known;
	recognizer->GetLanguages(&known);
	if (!known.HasString(language)
		|| recognizer->SetLanguage(language.String()) != B_OK) {
		languageMissing = true;
		give_back_recognizer(recognizer, model.String(), fFlags);
		return B_NAME_NOT_FOUND;
	}

	recognizer->SetTarget(BMessenger(this));
	recognizer->SetInterimInterval(fInterimInterval);
	LOG("model %s (%s), language %s, %s%s", model.String(),
		recognizer->ModelName(), language.String(),
		cached ? "still loaded" : "loaded in ",
		cached ? "" : (BString() << (system_time() - start) / 1000
			<< " ms").String());

	AutoLock locker(fLock);
	fRecognizer = recognizer;
	fModel = model;
	return B_OK;
}


void
Session::_Load()
{
	BString details;
	bool languageMissing = false;
	bool loaded = false;
	BString language;

	for (int32 i = 0; i < fLanguages.CountStrings() && !loaded; i++) {
		language = fLanguages.StringAt(i);
		BStringList candidates;
		if (fForcedModel.Length() > 0)
			candidates.Add(fForcedModel);
		else
			models_for_language(fInstalled, language, candidates);
		for (int32 j = 0; j < candidates.CountStrings() && !loaded; j++) {
			loaded = _LoadModel(candidates.StringAt(j), language, details,
				languageMissing) == B_OK;
		}
	}

	if (!loaded) {
		if (details.Length() > 0) {
			// a model that is there and does not load is the worse news
			_Fail(SUMMIT_SPEECH_MODEL_FAILED, details.String());
		} else if (languageMissing) {
			details.SetToFormat("no installed speech model knows the "
				"language \"%s\"", fLanguages.StringAt(0).String());
			_Fail(SUMMIT_SPEECH_NO_LANGUAGE, details.String());
		} else
			_Fail(SUMMIT_SPEECH_NO_MODEL, "no speech model is installed");
		return;
	}

	summit_speech_event event;
	memset(&event, 0, sizeof(event));
	event.type = SUMMIT_SPEECH_EVENT_READY;
	BString model;
	{
		AutoLock locker(fLock);
		model = fModel;
	}
	event.text = model.String();
	event.language = language.String();
	_Notify(event);

	AutoLock locker(fLock);
	_Pump();
}


/*!	The end of the session, on the looper's thread: the recogniser goes back
	(or is deleted), then this object and the looper. Does not return. */
void
Session::_Quit()
{
	BSpeechRecognizer* recognizer;
	BString model;
	{
		AutoLock locker(fLock);
		fQueue.clear();
		recognizer = fRecognizer;
		fRecognizer = NULL;
		model = fModel;
	}
	if (recognizer != NULL)
		give_back_recognizer(recognizer, model.String(), fFlags);

	BLooper* looper = fLooper;
	looper->RemoveHandler(this);
	delete this;
	// On its own thread a looper deletes itself and ends the thread.
	looper->Quit();
}


void
Session::_ResultReceived(BMessage* message)
{
	summit_speech_event event;
	memset(&event, 0, sizeof(event));
	event.type = SUMMIT_SPEECH_EVENT_RESULT;
	{
		AutoLock locker(fLock);
		// (of a recording that was cancelled, or of the session that had
		// the recogniser before)
		if (!fRecording || message->GetInt32("speech:token", -1) != fToken)
			return;
		event.utterance = fRecordingUtterance;
	}
	event.text = message->GetString("speech:text", "");
	event.final = message->GetBool("speech:final", false) ? 1 : 0;
	event.start = message->GetInt64("speech:start", 0);
	event.end = message->GetInt64("speech:end", 0);
	TRACE("utterance %u %s: \"%s\"", (unsigned)event.utterance,
		event.final ? "final" : "interim", event.text);
	_Notify(event);
}


void
Session::_RecordingFinished(BMessage* message)
{
	summit_speech_event event;
	memset(&event, 0, sizeof(event));
	event.type = SUMMIT_SPEECH_EVENT_UTTERANCE_DONE;
	event.status = message->GetInt32("speech:status", B_OK);
	{
		AutoLock locker(fLock);
		if (!fRecording || message->GetInt32("speech:token", -1) != fToken)
			return;
		event.utterance = fRecordingUtterance;
		fRecording = false;
		fFinishing = false;
	}
	TRACE("utterance %u done: %s, %.2f s of audio in %.2f s",
		(unsigned)event.utterance, strerror(event.status),
		message->GetInt64("speech:audio", 0) / 1e6,
		message->GetInt64("speech:duration", 0) / 1e6);
	_Notify(event);

	AutoLock locker(fLock);
	_Pump();
}


//! Called with the lock held.
status_t
Session::_StartRecording(double rate, uint32 index)
{
	media_raw_audio_format format;
	memset(&format, 0, sizeof(format));
	format.frame_rate = rate;
	format.channel_count = 1;
	format.format = media_raw_audio_format::B_AUDIO_FLOAT;
	format.byte_order = B_MEDIA_HOST_ENDIAN;

	status_t status = fRecognizer->Start(&format, &fToken);
	if (status != B_OK) {
		TRACE("Start() at %.0f Hz: %s", rate, strerror(status));
		return status;
	}
	fRecording = true;
	fFinishing = false;
	fRate = rate;
	fRecordingUtterance = index;
	return B_OK;
}


//! Called with the lock held, a recording open.
int
Session::_FeedRecognizer(const float* samples, size_t frames)
{
	status_t status = fRecognizer->Feed(samples, frames * sizeof(float));
	if (status == B_OK)
		return SUMMIT_SPEECH_OK;
	TRACE("Feed(): %s", strerror(status));
	return status == B_BUSY ? SUMMIT_SPEECH_OVERRUN : SUMMIT_SPEECH_FAILED;
}


/*!	Called with the lock held, on the looper's thread: the audio that waited
	goes to the recogniser, one utterance at a time. */
void
Session::_Pump()
{
	while (fRecognizer != NULL && !fRecording && !fQueue.empty()
		&& fError == SUMMIT_SPEECH_OK) {
		QueuedUtterance& utterance = fQueue.front();
		int error = SUMMIT_SPEECH_OK;
		if (_StartRecording(utterance.rate, utterance.index) != B_OK)
			error = SUMMIT_SPEECH_FAILED;
		else if (!utterance.samples.empty()) {
			error = _FeedRecognizer(utterance.samples.data(),
				utterance.samples.size());
		}
		if (error != SUMMIT_SPEECH_OK) {
			fError = error;
			fQueue.clear();
			// _Fail() takes the callback lock, never with this one held
			pthread_mutex_unlock(&fLock);
			_Fail(error, "the recogniser did not take the audio");
			pthread_mutex_lock(&fLock);
			return;
		}
		if (utterance.ended) {
			fRecognizer->Finish();
			fFinishing = true;
		}
		fQueue.pop_front();
	}
}


void
Session::_Fail(int error, const char* text)
{
	{
		AutoLock locker(fLock);
		fError = error;
		fQueue.clear();
		if (fRecognizer != NULL && fRecording)
			fRecognizer->Cancel();
		fRecording = false;
		fFinishing = false;
	}
	LOG("%s", text);

	summit_speech_event event;
	memset(&event, 0, sizeof(event));
	event.type = SUMMIT_SPEECH_EVENT_ERROR;
	event.error = error;
	event.text = text;
	_Notify(event);
}


void
Session::_Notify(const summit_speech_event& event)
{
	AutoLock locker(fCallbackLock);
	if (!fClosed)
		fCallback(fCookie, &event);
}

}	// namespace


// #pragma mark - the C interface


#define SUMMIT_SPEECH_EXPORT __attribute__((visibility("default")))


extern "C" SUMMIT_SPEECH_EXPORT int
summit_speech_api_version(void)
{
	return SUMMIT_SPEECH_API_VERSION;
}


extern "C" SUMMIT_SPEECH_EXPORT summit_speech_session*
summit_speech_create(const summit_speech_config* config,
	summit_speech_callback callback, void* cookie, int* _error, char* message,
	size_t messageSize)
{
	char unused[1];
	if (message == NULL || messageSize == 0) {
		message = unused;
		messageSize = sizeof(unused);
	}
	message[0] = '\0';
	int ignored;
	int& error = _error != NULL ? *_error : ignored;

	if (config == NULL || config->size < sizeof(summit_speech_config)
		|| callback == NULL) {
		snprintf(message, messageSize, "bad arguments");
		error = SUMMIT_SPEECH_BAD_ARGUMENT;
		return NULL;
	}

	Session* session = new(std::nothrow) Session(callback, cookie);
	if (session == NULL) {
		snprintf(message, messageSize, "out of memory");
		error = SUMMIT_SPEECH_FAILED;
		return NULL;
	}
	error = session->Init(config, message, messageSize);
	if (error != SUMMIT_SPEECH_OK) {
		LOG("%s", message);
		delete session;
		return NULL;
	}
	return (summit_speech_session*)session;
}


extern "C" SUMMIT_SPEECH_EXPORT int
summit_speech_feed(summit_speech_session* session, const float* samples,
	size_t frames, double rate)
{
	if (session == NULL)
		return SUMMIT_SPEECH_BAD_ARGUMENT;
	return ((Session*)session)->Feed(samples, frames, rate);
}


extern "C" SUMMIT_SPEECH_EXPORT int
summit_speech_end_utterance(summit_speech_session* session)
{
	if (session == NULL)
		return 0;
	return ((Session*)session)->EndUtterance();
}


extern "C" SUMMIT_SPEECH_EXPORT void
summit_speech_cancel(summit_speech_session* session)
{
	if (session != NULL)
		((Session*)session)->Cancel();
}


extern "C" SUMMIT_SPEECH_EXPORT void
summit_speech_destroy(summit_speech_session* session)
{
	if (session != NULL)
		((Session*)session)->Destroy();
}
