/* myobs-3d import: image decoding (stb_image, parallel), fallback to libobs/FFmpeg for other formats */
#include "import-internal.h"

#include <util/platform.h>
#include <util/threading.h>
#include <graphics/image-file.h>
#include <string.h>

#define STBI_WINDOWS_UTF8
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_MALLOC(sz) bmalloc(sz)
#define STBI_REALLOC(p, newsz) brealloc(p, newsz)
#define STBI_FREE(p) bfree(p)
#define STBI_FAILURE_USERMSG
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4100 4244 4245 4456 4457 4701 4702 4996)
#endif
#include "../../deps/stb/stb_image.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

/* FFmpeg path through libobs for formats stb does not know (webp, tiff, ...) */
static bool decode_with_obs(const char *path, struct imp_image *img)
{
	gs_image_file_ex_t f;
	gs_image_file_ex_init(&f, path, GS_IMAGE_ALPHA_STRAIGHT);
	bool ok = f.loaded && f.texture_data && f.cx && f.cy;
	if (ok) {
		size_t n = (size_t)f.cx * f.cy;
		img->pixels = bmalloc(n * 4);
		img->width = f.cx;
		img->height = f.cy;
		const uint8_t *s = f.texture_data;
		bool bgra = f.format == GS_BGRA || f.format == GS_BGRX;
		for (size_t i = 0; i < n; i++) {
			uint8_t *d = img->pixels + i * 4;
			d[0] = bgra ? s[i * 4 + 2] : s[i * 4 + 0];
			d[1] = s[i * 4 + 1];
			d[2] = bgra ? s[i * 4 + 0] : s[i * 4 + 2];
			d[3] = f.format == GS_BGRX ? 255 : s[i * 4 + 3];
		}
	}
	gs_image_file_ex_free(&f);
	return ok;
}

struct decode_shared {
	struct imp_ctx *ctx;
	volatile long next;
	volatile long done;
	pthread_mutex_t warn_mutex;
};

static void decode_one(struct decode_shared *sh, size_t i)
{
	struct imp_ctx *ctx = sh->ctx;
	struct imp_image *img = &ctx->scene->images[i];
	const struct imp_image_src *src = ctx->image_srcs ? &ctx->image_srcs[i] : NULL;
	int w = 0, h = 0, comp = 0;
	stbi_uc *px = NULL;
	const char *why = NULL;

	if (src && src->data) {
		if (src->size > 0x7fffffff)
			why = "embedded image too large";
		else
			px = stbi_load_from_memory(src->data, (int)src->size, &w, &h, &comp, 4);
		if (!px && !why)
			why = stbi_failure_reason();
	} else if (img->path && img->path[0] != '\x01') {
		px = stbi_load(img->path, &w, &h, &comp, 4);
		if (!px) {
			why = stbi_failure_reason();
			if (os_file_exists(img->path) && decode_with_obs(img->path, img)) {
				img->decoded = true;
				why = NULL;
			} else if (!os_file_exists(img->path)) {
				why = "file not found";
			}
		}
	} else {
		why = "no image data";
	}

	if (px) {
		img->pixels = px;
		img->width = (uint32_t)w;
		img->height = (uint32_t)h;
		img->decoded = true;
	}
	if (img->decoded) {
		size_t n = (size_t)img->width * img->height;
		const uint8_t *p = img->pixels;
		for (size_t k = 0; k < n; k++) {
			if (p[k * 4 + 3] != 255) {
				img->has_alpha = true;
				break;
			}
		}
	} else {
		pthread_mutex_lock(&sh->warn_mutex);
		imp_warn(ctx, "image '%s' could not be decoded: %s", img->path ? img->path : (img->name ? img->name : "?"),
			 why ? why : "unknown");
		pthread_mutex_unlock(&sh->warn_mutex);
	}
}

static void *decode_thread(void *param)
{
	struct decode_shared *sh = param;
	struct imp_ctx *ctx = sh->ctx;
	size_t n = ctx->scene->num_images;
	os_set_thread_name("myobs-3d: image decode");
	for (;;) {
		long i = os_atomic_inc_long(&sh->next) - 1;
		if (i < 0 || (size_t)i >= n || imp_cancelled(ctx))
			break;
		decode_one(sh, (size_t)i);
		long d = os_atomic_inc_long(&sh->done);
		imp_set_progress(ctx, "images", 0.6f + 0.4f * (float)d / (float)n);
	}
	return NULL;
}

void imp_decode_images(struct imp_ctx *ctx)
{
	size_t n = ctx->scene->num_images;
	if (!n)
		return;
	struct decode_shared sh = {0};
	sh.ctx = ctx;
	pthread_mutex_init(&sh.warn_mutex, NULL);

	int cores = os_get_logical_cores();
	size_t nthreads = (size_t)(cores > 1 ? cores - 1 : 1);
	if (nthreads > 8)
		nthreads = 8;
	if (nthreads > n)
		nthreads = n;

	pthread_t threads[8];
	size_t started = 0;
	for (size_t t = 1; t < nthreads; t++) {
		if (pthread_create(&threads[started], NULL, decode_thread, &sh) == 0)
			started++;
	}
	decode_thread(&sh); /* this thread helps */
	for (size_t t = 0; t < started; t++)
		pthread_join(threads[t], NULL);
	pthread_mutex_destroy(&sh.warn_mutex);
}
