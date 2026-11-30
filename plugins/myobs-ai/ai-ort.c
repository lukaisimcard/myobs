/* ONNX Runtime loader and session helpers (C API, DirectML execution provider with CPU fallback). */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define COBJMACROS
#include <dxgi.h>

#include <obs-module.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <util/threading.h>
#include <string.h>

#include "ai-ort.h"

static HMODULE g_dml_dll, g_ort_dll;
static const OrtApi *g_api;
static OrtEnv *g_env;
static OrtMemoryInfo *g_cpu_mem;
static char g_version[32];

/* first member of OrtDmlApi (dml_provider_factory.h needs the D3D12 / DirectML headers) */
typedef struct {
	OrtStatus *(ORT_API_CALL *SessionOptionsAppendExecutionProvider_DML)(OrtSessionOptions *options,
									     int device_id);
} ai_dml_api;
static const ai_dml_api *g_dml;

const OrtApi *ai_ort(void)
{
	return g_api;
}

bool ai_ort_available(void)
{
	return g_api && g_env;
}

const char *ai_ort_version(void)
{
	return g_version;
}

/* returns true (and logs, frees) if st is an error */
static bool failed(OrtStatus *st, const char *what)
{
	if (!st)
		return false;
	blog(LOG_WARNING, "[myobs-ai] %s: %s", what, g_api->GetErrorMessage(st));
	g_api->ReleaseStatus(st);
	return true;
}

static void ORT_API_CALL ort_logger(void *param, OrtLoggingLevel severity, const char *category,
				    const char *logid, const char *code_location, const char *message)
{
	UNUSED_PARAMETER(param);
	UNUSED_PARAMETER(logid);
	UNUSED_PARAMETER(code_location);
	int lvl = severity >= ORT_LOGGING_LEVEL_ERROR ? LOG_WARNING : LOG_DEBUG;
	blog(lvl, "[myobs-ai] onnxruntime %s: %s", category ? category : "", message ? message : "");
}

static HMODULE load_beside(const wchar_t *dir, const wchar_t *name)
{
	wchar_t path[MAX_PATH * 2];
	_snwprintf(path, MAX_PATH * 2, L"%s\\%s", dir, name);
	path[MAX_PATH * 2 - 1] = 0;
	HMODULE m = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!m)
		blog(LOG_WARNING, "[myobs-ai] could not load %ls (error %lu)", path, GetLastError());
	return m;
}

bool ai_ort_init(void)
{
	if (g_api)
		return true;

	const char *bin = obs_get_module_binary_path(obs_current_module());
	if (!bin) {
		blog(LOG_WARNING, "[myobs-ai] module path unknown");
		return false;
	}
	wchar_t *wbin = NULL;
	os_utf8_to_wcs_ptr(bin, 0, &wbin);
	if (!wbin)
		return false;
	wchar_t *slash = wcsrchr(wbin, L'\\');
	wchar_t *slash2 = wcsrchr(wbin, L'/');
	if (slash2 > slash)
		slash = slash2;
	if (slash)
		*slash = 0;

	/* DirectML.dll first so onnxruntime.dll binds to ours, not the older System32 copy */
	g_dml_dll = load_beside(wbin, L"DirectML.dll");
	g_ort_dll = load_beside(wbin, L"onnxruntime.dll");
	bfree(wbin);
	if (!g_ort_dll)
		return false;

	typedef const OrtApiBase *(ORT_API_CALL * get_api_base_t)(void);
	get_api_base_t get_base = (get_api_base_t)GetProcAddress(g_ort_dll, "OrtGetApiBase");
	const OrtApiBase *base = get_base ? get_base() : NULL;
	const OrtApi *api = base ? base->GetApi(ORT_API_VERSION) : NULL;
	if (!api) {
		blog(LOG_WARNING, "[myobs-ai] onnxruntime.dll does not provide API version %d", ORT_API_VERSION);
		FreeLibrary(g_ort_dll);
		g_ort_dll = NULL;
		return false;
	}
	g_api = api;
	snprintf(g_version, sizeof(g_version), "%s", base->GetVersionString());

	if (failed(g_api->CreateEnvWithCustomLogger(ort_logger, NULL, ORT_LOGGING_LEVEL_ERROR, "myobs-ai", &g_env),
		   "CreateEnv")) {
		g_env = NULL;
		return false;
	}
	g_api->DisableTelemetryEvents(g_env);
	failed(g_api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &g_cpu_mem), "CreateCpuMemoryInfo");

	const void *dml = NULL;
	if (g_dml_dll && !failed(g_api->GetExecutionProviderApi("DML", ORT_API_VERSION, &dml), "DirectML API"))
		g_dml = dml;

	blog(LOG_INFO, "[myobs-ai] ONNX Runtime %s loaded, DirectML %s", g_version, g_dml ? "available" : "NOT available");
	return true;
}

void ai_ort_shutdown(void)
{
	if (g_api) {
		if (g_cpu_mem)
			g_api->ReleaseMemoryInfo(g_cpu_mem);
		if (g_env)
			g_api->ReleaseEnv(g_env);
	}
	g_cpu_mem = NULL;
	g_env = NULL;
	g_api = NULL;
	g_dml = NULL;
	/* the DLLs stay loaded: DirectML worker threads may still be winding down */
}

void ai_adapter_name(int adapter, char *buf, size_t size)
{
	buf[0] = 0;
	IDXGIFactory1 *factory = NULL;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)))
		return;
	IDXGIAdapter1 *a = NULL;
	if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, (UINT)adapter, &a))) {
		DXGI_ADAPTER_DESC1 desc;
		if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &desc)))
			os_wcs_to_utf8(desc.Description, 0, buf, size);
		IDXGIAdapter1_Release(a);
	}
	IDXGIFactory1_Release(factory);
}

/* ------------------------------------------------------------------------- */

static void free_io(struct ai_session *s)
{
	OrtAllocator *alloc = NULL;
	g_api->GetAllocatorWithDefaultOptions(&alloc);
	for (size_t i = 0; i < s->n_in; i++)
		if (s->in_names[i])
			alloc->Free(alloc, s->in_names[i]);
	for (size_t i = 0; i < s->n_out; i++)
		if (s->out_names[i])
			alloc->Free(alloc, s->out_names[i]);
	memset(s->in_names, 0, sizeof(s->in_names));
	memset(s->out_names, 0, sizeof(s->out_names));
	s->n_in = s->n_out = 0;
}

static void read_shape(OrtTypeInfo *ti, int64_t *dims, size_t *ndim)
{
	const OrtTensorTypeAndShapeInfo *tsi = NULL;
	*ndim = 0;
	if (failed(g_api->CastTypeInfoToTensorInfo(ti, &tsi), "CastTypeInfoToTensorInfo") || !tsi)
		return;
	size_t n = 0;
	g_api->GetDimensionsCount(tsi, &n);
	if (n > 4)
		n = 4;
	int64_t tmp[16] = {0};
	g_api->GetDimensions(tsi, tmp, n);
	memcpy(dims, tmp, n * sizeof(int64_t));
	*ndim = n;
}

static bool read_io(struct ai_session *s)
{
	OrtAllocator *alloc = NULL;
	g_api->GetAllocatorWithDefaultOptions(&alloc);
	size_t ni = 0, no = 0;
	g_api->SessionGetInputCount(s->session, &ni);
	g_api->SessionGetOutputCount(s->session, &no);
	if (ni > AI_MAX_IO || no > AI_MAX_IO || !ni || !no) {
		blog(LOG_WARNING, "[myobs-ai] model has %zu inputs / %zu outputs (supported: 1 to %d)", ni, no, AI_MAX_IO);
		return false;
	}
	for (size_t i = 0; i < ni; i++) {
		OrtTypeInfo *ti = NULL;
		if (failed(g_api->SessionGetInputName(s->session, i, alloc, &s->in_names[i]), "input name"))
			return false;
		s->n_in = i + 1;
		if (!failed(g_api->SessionGetInputTypeInfo(s->session, i, &ti), "input type")) {
			read_shape(ti, s->in_shape[i], &s->in_ndim[i]);
			g_api->ReleaseTypeInfo(ti);
		}
	}
	for (size_t i = 0; i < no; i++) {
		OrtTypeInfo *ti = NULL;
		if (failed(g_api->SessionGetOutputName(s->session, i, alloc, &s->out_names[i]), "output name"))
			return false;
		s->n_out = i + 1;
		if (!failed(g_api->SessionGetOutputTypeInfo(s->session, i, &ti), "output type")) {
			read_shape(ti, s->out_shape[i], &s->out_ndim[i]);
			g_api->ReleaseTypeInfo(ti);
		}
	}
	return true;
}

static OrtSession *open_session(const char *path, bool gpu, int adapter, int threads)
{
	OrtSessionOptions *so = NULL;
	if (failed(g_api->CreateSessionOptions(&so), "CreateSessionOptions"))
		return NULL;
	g_api->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL);
	g_api->SetIntraOpNumThreads(so, threads);
	g_api->SetInterOpNumThreads(so, 1);
	if (gpu) {
		/* required by the DirectML execution provider */
		g_api->DisableMemPattern(so);
		g_api->SetSessionExecutionMode(so, ORT_SEQUENTIAL);
		if (failed(g_dml->SessionOptionsAppendExecutionProvider_DML(so, adapter), "DirectML provider")) {
			g_api->ReleaseSessionOptions(so);
			return NULL;
		}
	}
	wchar_t *wpath = NULL;
	os_utf8_to_wcs_ptr(path, 0, &wpath);
	OrtSession *sess = NULL;
	if (wpath && failed(g_api->CreateSession(g_env, wpath, so, &sess), gpu ? "session (DirectML)" : "session (CPU)"))
		sess = NULL;
	bfree(wpath);
	g_api->ReleaseSessionOptions(so);
	return sess;
}

static bool build(struct ai_session *s, bool gpu)
{
	s->session = open_session(s->path, gpu, s->adapter, s->threads);
	if (!s->session)
		return false;
	s->gpu = gpu;
	if (!read_io(s)) {
		free_io(s);
		g_api->ReleaseSession(s->session);
		s->session = NULL;
		return false;
	}
	if (gpu) {
		char name[128];
		ai_adapter_name(s->adapter, name, sizeof(name));
		snprintf(s->device, sizeof(s->device), "GPU (DirectML, adapter %d: %s)", s->adapter,
			 name[0] ? name : "?");
	} else {
		snprintf(s->device, sizeof(s->device), "CPU (%d threads)", s->threads);
	}
	return true;
}

struct ai_session *ai_session_create(const char *model_path, bool use_gpu, int adapter, int threads)
{
	if (!ai_ort_available() || !model_path)
		return NULL;
	struct ai_session *s = bzalloc(sizeof(*s));
	s->path = bstrdup(model_path);
	s->adapter = adapter < 0 ? 0 : adapter;
	s->threads = threads < 0 ? 0 : threads;
	if (!s->threads) {
		/* auto: a few threads per filter, so several AI filters do not oversubscribe the CPU */
		int cores = os_get_physical_cores();
		s->threads = cores >= 8 ? 4 : (cores >= 4 ? 2 : 1);
	}
	bool ok = false;
	/* several filters creating (DirectML) sessions at the same moment can crash the runtime: one at a time */
	static pthread_mutex_t create_mutex = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&create_mutex);
	if (use_gpu && g_dml)
		ok = build(s, true);
	if (!ok)
		ok = build(s, false);
	pthread_mutex_unlock(&create_mutex);
	if (!ok) {
		bfree(s->path);
		bfree(s);
		return NULL;
	}
	return s;
}

void ai_session_destroy(struct ai_session *s)
{
	if (!s)
		return;
	if (g_api) {
		free_io(s);
		if (s->session)
			g_api->ReleaseSession(s->session);
	}
	bfree(s->path);
	bfree(s);
}

int ai_session_input_index(const struct ai_session *s, const char *name)
{
	for (size_t i = 0; i < s->n_in; i++)
		if (strcmp(s->in_names[i], name) == 0)
			return (int)i;
	return -1;
}

int ai_session_output_index(const struct ai_session *s, const char *name)
{
	for (size_t i = 0; i < s->n_out; i++)
		if (strcmp(s->out_names[i], name) == 0)
			return (int)i;
	return -1;
}

bool ai_session_run(struct ai_session *s, size_t n_in, const char *const *in_names, OrtValue *const *inputs,
		    size_t n_out, const char *const *out_names, OrtValue **outputs)
{
	if (!s || !s->session)
		return false;
	OrtStatus *st = g_api->Run(s->session, NULL, in_names, (const OrtValue *const *)inputs, n_in, out_names, n_out,
				   outputs);
	if (!st)
		return true;
	blog(LOG_WARNING, "[myobs-ai] inference failed on %s: %s", s->device, g_api->GetErrorMessage(st));
	g_api->ReleaseStatus(st);
	for (size_t i = 0; i < n_out; i++) {
		ai_value_free(outputs[i]);
		outputs[i] = NULL;
	}
	if (s->gpu) {
		blog(LOG_WARNING, "[myobs-ai] falling back to the CPU for %s", s->path);
		free_io(s);
		g_api->ReleaseSession(s->session);
		s->session = NULL;
		build(s, false);
	}
	return false;
}

OrtValue *ai_tensor_wrap(float *data, const int64_t *shape, size_t ndim)
{
	size_t count = 1;
	for (size_t i = 0; i < ndim; i++)
		count *= (size_t)shape[i];
	OrtValue *v = NULL;
	if (failed(g_api->CreateTensorWithDataAsOrtValue(g_cpu_mem, data, count * sizeof(float), shape, ndim,
							 ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &v),
		   "CreateTensor"))
		return NULL;
	return v;
}

float *ai_tensor_data(OrtValue *v, int64_t *shape, size_t *ndim)
{
	if (!v)
		return NULL;
	if (shape && ndim) {
		OrtTensorTypeAndShapeInfo *info = NULL;
		*ndim = 0;
		if (!failed(g_api->GetTensorTypeAndShape(v, &info), "GetTensorTypeAndShape")) {
			size_t n = 0;
			g_api->GetDimensionsCount(info, &n);
			int64_t tmp[16] = {0};
			if (n > 16)
				n = 16;
			g_api->GetDimensions(info, tmp, n);
			if (n > 4)
				n = 4;
			memcpy(shape, tmp, n * sizeof(int64_t));
			*ndim = n;
			g_api->ReleaseTensorTypeAndShapeInfo(info);
		}
	}
	void *p = NULL;
	if (failed(g_api->GetTensorMutableData(v, &p), "GetTensorMutableData"))
		return NULL;
	return p;
}

void ai_value_free(OrtValue *v)
{
	if (v && g_api)
		g_api->ReleaseValue(v);
}
