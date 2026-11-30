#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void myobs_multistream_load(void);
void myobs_multistream_unload(void);

void myobs_capture_doctor_load(void);
void myobs_capture_doctor_unload(void);
void myobs_capture_doctor_ui_load(void);
/* stops the detector thread and frees its GPU objects (on frontend exit, while graphics exist) */
void myobs_capture_doctor_shutdown(void);
bool myobs_capture_doctor_enabled_saved(void);

/* capture doctor: set/get detection on/off (persisted by the UI side) */
void myobs_capture_doctor_set_enabled(bool enabled);
bool myobs_capture_doctor_enabled(void);

/* called by the detector thread; shows a notification on the UI thread.
 * source_type is the source id (game_capture, window_capture, monitor_capture...) */
void myobs_capture_doctor_notify(const char *source_name, const char *source_type, const char *hints);

#ifdef __cplusplus
}
#endif
