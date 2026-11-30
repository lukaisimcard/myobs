/* caption bus, text helpers and the .srt writer */

#include "captions.h"

#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/darray.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* ---- bus ------------------------------------------------------------------ */

struct bus_entry {
	char *channel;
	struct dstr text;
	bool final;
	uint64_t serial;
	uint64_t time_ns;
};

static pthread_mutex_t bus_mutex;
static DARRAY(struct bus_entry) bus;
static uint64_t bus_serial;

void cap_bus_init(void)
{
	pthread_mutex_init(&bus_mutex, NULL);
	da_init(bus);
}

void cap_bus_free(void)
{
	for (size_t i = 0; i < bus.num; i++) {
		bfree(bus.array[i].channel);
		dstr_free(&bus.array[i].text);
	}
	da_free(bus);
	pthread_mutex_destroy(&bus_mutex);
}

void cap_bus_publish(const char *channel, const char *text, bool final)
{
	if (!channel)
		channel = "";
	pthread_mutex_lock(&bus_mutex);
	struct bus_entry *e = NULL;
	for (size_t i = 0; i < bus.num; i++)
		if (strcmp(bus.array[i].channel, channel) == 0)
			e = &bus.array[i];
	if (!e) {
		e = da_push_back_new(bus);
		e->channel = bstrdup(channel);
	}
	dstr_copy(&e->text, text ? text : "");
	e->final = final;
	e->serial = ++bus_serial;
	e->time_ns = os_gettime_ns();
	pthread_mutex_unlock(&bus_mutex);
}

uint64_t cap_bus_get(const char *channel, struct dstr *out, bool *final, uint64_t *age_ns)
{
	uint64_t serial = 0;
	pthread_mutex_lock(&bus_mutex);
	struct bus_entry *best = NULL;
	for (size_t i = 0; i < bus.num; i++) {
		struct bus_entry *e = &bus.array[i];
		if (channel && *channel) {
			if (strcmp(e->channel, channel) == 0)
				best = e;
		} else if (!best || e->serial > best->serial) {
			best = e;
		}
	}
	if (best) {
		dstr_copy(out, best->text.array ? best->text.array : "");
		if (final)
			*final = best->final;
		if (age_ns)
			*age_ns = os_gettime_ns() - best->time_ns;
		serial = best->serial;
	}
	pthread_mutex_unlock(&bus_mutex);
	return serial;
}

/* ---- text helpers -------------------------------------------------------- */

static const char *censor_stems[] = {"fuck", "shit",   "cunt",  "bitch", "asshole", "motherf",
				     "bullshit", "whore", "slut", "bastard", "dickhead", "wank"};
static const char *censor_exact[] = {"dick", "dicks", "cock", "cocks", "piss", "pissed", "twat", "prick"};

static bool word_matches(const char *w, size_t n)
{
	char low[64];
	if (n >= sizeof(low))
		return false;
	for (size_t i = 0; i < n; i++)
		low[i] = (char)tolower((unsigned char)w[i]);
	low[n] = 0;
	for (size_t i = 0; i < sizeof(censor_stems) / sizeof(censor_stems[0]); i++)
		if (strncmp(low, censor_stems[i], strlen(censor_stems[i])) == 0)
			return true;
	for (size_t i = 0; i < sizeof(censor_exact) / sizeof(censor_exact[0]); i++)
		if (strcmp(low, censor_exact[i]) == 0)
			return true;
	return false;
}

void cap_censor(struct dstr *text)
{
	if (!text->array)
		return;
	char *p = text->array;
	while (*p) {
		if (!isalpha((unsigned char)*p)) {
			p++;
			continue;
		}
		char *s = p;
		while (*p && (isalpha((unsigned char)*p) || *p == '\''))
			p++;
		if (word_matches(s, (size_t)(p - s)))
			for (char *q = s + 1; q < p; q++)
				*q = '*';
	}
}

void cap_clean(struct dstr *text)
{
	if (!text->array)
		return;
	struct dstr out = {0};
	const char *p = text->array;
	while (*p) {
		const char open = *p;
		const char close = open == '[' ? ']' : open == '(' ? ')' : open == '*' ? '*' : 0;
		if (close) {
			const char *end = strchr(p + 1, close);
			if (end) {
				p = end + 1;
				continue;
			}
		}
		dstr_ncat(&out, p, 1);
		p++;
	}
	/* collapse whitespace and trim */
	struct dstr res = {0};
	bool space = false;
	for (const char *q = out.array ? out.array : ""; *q; q++) {
		if (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') {
			space = res.len > 0;
			continue;
		}
		if (space)
			dstr_cat(&res, " ");
		space = false;
		dstr_ncat(&res, q, 1);
	}
	while (res.len && (res.array[0] == '-' || res.array[0] == ' '))
		dstr_remove(&res, 0, 1);
	dstr_free(&out);
	dstr_free(text);
	*text = res;
}

static size_t utf8_len(const char *s, size_t n)
{
	size_t c = 0;
	for (size_t i = 0; i < n; i++)
		if (((unsigned char)s[i] & 0xC0) != 0x80)
			c++;
	return c;
}

void cap_wrap_tail(const char *text, int chars_per_line, int lines, struct dstr *out)
{
	dstr_free(out);
	if (!text || !*text)
		return;
	if (chars_per_line < 8)
		chars_per_line = 8;
	if (lines < 1)
		lines = 1;

	DARRAY(struct dstr) ls;
	da_init(ls);
	struct dstr cur = {0};
	size_t cur_chars = 0;
	const char *p = text;
	while (*p) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		const char *s = p;
		while (*p && *p != ' ')
			p++;
		const size_t n = (size_t)(p - s);
		const size_t wc = utf8_len(s, n);
		if (cur.len && cur_chars + 1 + wc > (size_t)chars_per_line) {
			da_push_back(ls, &cur);
			memset(&cur, 0, sizeof(cur));
			cur_chars = 0;
		}
		if (cur.len) {
			dstr_cat(&cur, " ");
			cur_chars++;
		}
		dstr_ncat(&cur, s, n);
		cur_chars += wc;
	}
	if (cur.len)
		da_push_back(ls, &cur);
	else
		dstr_free(&cur);

	const size_t first = ls.num > (size_t)lines ? ls.num - (size_t)lines : 0;
	for (size_t i = first; i < ls.num; i++) {
		if (out->len)
			dstr_cat(out, "\n");
		dstr_cat_dstr(out, &ls.array[i]);
	}
	for (size_t i = 0; i < ls.num; i++)
		dstr_free(&ls.array[i]);
	da_free(ls);
}

/* ---- srt ----------------------------------------------------------------- */

struct srt_entry {
	char *text;
	uint64_t start, end;
};

static pthread_mutex_t srt_mutex;
static DARRAY(struct srt_entry) srt;
static bool srt_active;
static uint64_t srt_start_ns;

static void srt_clear(void)
{
	for (size_t i = 0; i < srt.num; i++)
		bfree(srt.array[i].text);
	da_free(srt);
}

void cap_srt_add(const char *text, uint64_t start_ns, uint64_t end_ns)
{
	pthread_mutex_lock(&srt_mutex);
	if (srt_active && text && *text) {
		struct srt_entry *e = da_push_back_new(srt);
		e->text = bstrdup(text);
		e->start = start_ns > srt_start_ns ? start_ns - srt_start_ns : 0;
		e->end = end_ns > srt_start_ns ? end_ns - srt_start_ns : 0;
		if (e->end <= e->start)
			e->end = e->start + 1000000000ULL;
	}
	pthread_mutex_unlock(&srt_mutex);
}

static void srt_time(FILE *f, uint64_t ns)
{
	const uint64_t ms = ns / 1000000ULL;
	fprintf(f, "%02u:%02u:%02u,%03u", (unsigned)(ms / 3600000ULL), (unsigned)(ms / 60000ULL % 60),
		(unsigned)(ms / 1000ULL % 60), (unsigned)(ms % 1000ULL));
}

static void srt_write(const char *recording)
{
	struct dstr path = {0};
	dstr_copy(&path, recording);
	const char *dot = strrchr(path.array, '.');
	const char *slash = strrchr(path.array, '/');
	const char *bslash = strrchr(path.array, '\\');
	if (bslash > slash)
		slash = bslash;
	if (dot && (!slash || dot > slash))
		dstr_resize(&path, (size_t)(dot - path.array));
	dstr_cat(&path, ".srt");

	pthread_mutex_lock(&srt_mutex);
	FILE *f = srt.num ? os_fopen(path.array, "wb") : NULL;
	if (f) {
		for (size_t i = 0; i < srt.num; i++) {
			uint64_t end = srt.array[i].end;
			/* do not overlap the next caption */
			if (i + 1 < srt.num && end > srt.array[i + 1].start)
				end = srt.array[i + 1].start;
			fprintf(f, "%zu\r\n", i + 1);
			srt_time(f, srt.array[i].start);
			fprintf(f, " --> ");
			srt_time(f, end);
			fprintf(f, "\r\n%s\r\n\r\n", srt.array[i].text);
		}
		fclose(f);
		blog(LOG_INFO, "[myobs-captions] wrote %zu captions to %s", srt.num, path.array);
	}
	srt_clear();
	pthread_mutex_unlock(&srt_mutex);
	dstr_free(&path);
}

static void srt_event(enum obs_frontend_event event, void *param)
{
	UNUSED_PARAMETER(param);
	if (event == OBS_FRONTEND_EVENT_RECORDING_STARTED) {
		pthread_mutex_lock(&srt_mutex);
		srt_clear();
		srt_start_ns = os_gettime_ns();
		srt_active = true;
		pthread_mutex_unlock(&srt_mutex);
	} else if (event == OBS_FRONTEND_EVENT_RECORDING_STOPPED) {
		pthread_mutex_lock(&srt_mutex);
		srt_active = false;
		pthread_mutex_unlock(&srt_mutex);
		char *last = obs_frontend_get_last_recording();
		if (last && *last)
			srt_write(last);
		else {
			pthread_mutex_lock(&srt_mutex);
			srt_clear();
			pthread_mutex_unlock(&srt_mutex);
		}
		bfree(last);
	}
}

void cap_srt_init(void)
{
	pthread_mutex_init(&srt_mutex, NULL);
	da_init(srt);
	obs_frontend_add_event_callback(srt_event, NULL);
}

void cap_srt_free(void)
{
	obs_frontend_remove_event_callback(srt_event, NULL);
	srt_clear();
	pthread_mutex_destroy(&srt_mutex);
}
