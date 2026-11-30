#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <onnxruntime_c_api.h>

/* ONNX Runtime (DirectML build) loaded at runtime from the plugin folder. */

bool ai_ort_init(void);
void ai_ort_shutdown(void);
bool ai_ort_available(void);
const char *ai_ort_version(void);
const OrtApi *ai_ort(void);

/* DXGI adapter description ("NVIDIA GeForce RTX 3060"), "" if unknown */
void ai_adapter_name(int adapter, char *buf, size_t size);

#define AI_MAX_IO 16

struct ai_session {
	OrtSession *session;
	bool gpu;
	char device[160]; /* "DirectML (GPU 0: ...)" or "CPU (n threads)" */
	char *path;
	int adapter, threads;
	size_t n_in, n_out;
	char *in_names[AI_MAX_IO], *out_names[AI_MAX_IO];
	int64_t in_shape[AI_MAX_IO][4];
	size_t in_ndim[AI_MAX_IO];
	int64_t out_shape[AI_MAX_IO][4];
	size_t out_ndim[AI_MAX_IO];
};

/* use_gpu: try DirectML on the given DXGI adapter first, fall back to CPU */
struct ai_session *ai_session_create(const char *model_path, bool use_gpu, int adapter, int threads);
void ai_session_destroy(struct ai_session *s);
int ai_session_input_index(const struct ai_session *s, const char *name);
int ai_session_output_index(const struct ai_session *s, const char *name);

/* outputs[i] must be NULL on entry (allocated by ORT, free with ai_value_free). A failure on DirectML
 * rebuilds the session on the CPU once (the caller just retries next frame). */
bool ai_session_run(struct ai_session *s, size_t n_in, const char *const *in_names, OrtValue *const *inputs,
		    size_t n_out, const char *const *out_names, OrtValue **outputs);

/* tensor wrapping caller-owned float memory */
OrtValue *ai_tensor_wrap(float *data, const int64_t *shape, size_t ndim);
/* float data and shape (up to 4 dims) of a tensor */
float *ai_tensor_data(OrtValue *v, int64_t *shape, size_t *ndim);
void ai_value_free(OrtValue *v);
