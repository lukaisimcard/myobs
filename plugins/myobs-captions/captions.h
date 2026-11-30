#pragma once

#include <obs-module.h>
#include <util/threading.h>
#include <util/dstr.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAP_SAMPLE_RATE 16000

/* ---- engine: whisper.cpp on its own thread ------------------------------- */

struct cap_engine_params {
	char *model_path; /* bfree'd by the engine copy */
	char language[8]; /* "auto", "en", ... */
	bool translate;   /* translate to English */
	int step_ms;      /* how often to run on the growing segment (partial results) */
	int max_segment_ms;
	int silence_ms; /* trailing silence that ends a segment */
	float vad_threshold;
	int threads;
};

/* text is UTF-8, final = segment finished. start/end are os_gettime_ns based. Called on the worker thread. */
typedef void (*cap_result_cb)(void *param, const char *text, bool final, uint64_t start_ns, uint64_t end_ns);

struct cap_engine;

struct cap_engine *cap_engine_create(const struct cap_engine_params *p, cap_result_cb cb, void *param);
void cap_engine_destroy(struct cap_engine *e);
/* new parameters; the model is reloaded on the worker if the path changed */
void cap_engine_update(struct cap_engine *e, const struct cap_engine_params *p);
/* mono float samples at `rate`. Only copies under a short lock, safe on the audio thread. */
void cap_engine_push(struct cap_engine *e, const float *mono, size_t frames, uint32_t rate, uint64_t timestamp);
/* drop the audio buffered so far (source deactivated, seek) */
void cap_engine_reset(struct cap_engine *e);
bool cap_engine_ready(struct cap_engine *e);

/* ---- caption bus: filters publish, caption sources show ----------------- */

/* channel is the name of the audio source the filter is on */
void cap_bus_publish(const char *channel, const char *text, bool final);
/* copies the latest caption of `channel` (or of any channel if channel is NULL/empty) into out.
 * Returns the serial number, which changes with every new text. age_ns = time since it was published. */
uint64_t cap_bus_get(const char *channel, struct dstr *out, bool *final, uint64_t *age_ns);
void cap_bus_init(void);
void cap_bus_free(void);

/* ---- text helpers --------------------------------------------------------- */

/* replace common profanities with f*** style, in place on a dstr */
void cap_censor(struct dstr *text);
/* remove whisper non-speech annotations like [BLANK_AUDIO], (music), * coughs * and trim */
void cap_clean(struct dstr *text);
/* keep at most `lines` lines of `chars_per_line` (word wrapped), keeping the end of the text */
void cap_wrap_tail(const char *text, int chars_per_line, int lines, struct dstr *out);

/* ---- srt writer (module wide, driven by frontend recording events) ------ */

void cap_srt_init(void);
void cap_srt_free(void);
void cap_srt_add(const char *text, uint64_t start_ns, uint64_t end_ns);

/* ---- registration ------------------------------------------------------- */

extern struct obs_source_info cap_filter_info;
extern struct obs_source_info cap_source_info;

extern bool cap_test_mode;
void cap_source_free_graphics(void);

#ifdef __cplusplus
}
#endif
