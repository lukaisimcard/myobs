/* C ABI of ntsc-ffi (Rust staticlib wrapping the ntsc-rs core). Keep in sync with ntsc-ffi/src/lib.rs. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum ntsc_kind {
	NTSC_KIND_ENUM = 0,
	NTSC_KIND_PERCENT = 1,
	NTSC_KIND_INT = 2,
	NTSC_KIND_FLOAT = 3,
	NTSC_KIND_BOOL = 4,
	NTSC_KIND_GROUP = 5,
};

struct ntsc_desc {
	const char *name; /* ntsc-rs preset JSON key, also used as the OBS setting name */
	const char *label;
	const char *description; /* may be NULL */
	int32_t kind;
	int32_t parent; /* index of the parent group, -1 at top level */
	int32_t logarithmic;
	double min;
	double max;
	uint32_t num_options;
};

typedef struct NtscSettings ntsc_settings;
typedef struct NtscProcessor ntsc_processor;

const char *ntsc_version(void);
uint32_t ntsc_desc_count(void);
bool ntsc_desc_get(uint32_t index, struct ntsc_desc *out);
bool ntsc_desc_option(uint32_t index, uint32_t option, const char **label, const char **description, uint32_t *value);

ntsc_settings *ntsc_settings_new(void);
ntsc_settings *ntsc_settings_clone(const ntsc_settings *s);
void ntsc_settings_free(ntsc_settings *s);
double ntsc_settings_get(const ntsc_settings *s, uint32_t index);
bool ntsc_settings_set(ntsc_settings *s, uint32_t index, double value);
ntsc_settings *ntsc_settings_from_json(const char *json, char **err);
char *ntsc_settings_to_json(const ntsc_settings *s);
void ntsc_string_free(char *s);

ntsc_processor *ntsc_processor_new(void);
void ntsc_processor_free(ntsc_processor *p);
bool ntsc_process_rgba(ntsc_processor *p, const ntsc_settings *s, const uint8_t *src, uint32_t src_stride, uint8_t *dst,
		       uint32_t dst_stride, uint32_t width, uint32_t height, uint64_t frame_num);

#ifdef __cplusplus
}
#endif
