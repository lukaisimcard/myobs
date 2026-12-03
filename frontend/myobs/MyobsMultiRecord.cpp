/* myobs: Multi-Record dock (Docks > Multi-Record (myobs)).
 * Record multiple scenes and video sources simultaneously (each to its own video file), and
 * record multiple audio sources (mic, game, window, speaker, music, etc.) separated from each
 * other into individual audio files (WAV / FLAC / M4A) with timestamp-aligned silence padding.
 * Zero cost when idle: no views, encoders, audio callbacks, or writer threads exist until started. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/threading.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std;

namespace myobs {
namespace {

static const char *kPrefEncoders[] = {"obs_nvenc_h264_tex", "jim_nvenc", "obs_nvenc_hevc_tex", "h264_texture_amf",
				      "obs_qsv11_v2",       "obs_qsv11", "obs_x264"};

static bool EncoderUsable(const char *id)
{
	const char *eid = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &eid); i++) {
		if (strcmp(eid, id) == 0) {
			uint32_t caps = obs_get_encoder_caps(id);
			return (caps & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL)) == 0;
		}
	}
	return false;
}

static const char *DefaultEncoder()
{
	for (const char *id : kPrefEncoders) {
		if (EncoderUsable(id))
			return id;
	}
	return "obs_x264";
}

static QString SanitizeName(const QString &name)
{
	QString out = name.trimmed();
	if (out.isEmpty())
		out = "Source";
	for (QChar &c : out) {
		if (QString("\\/:*?\"<>|").contains(c))
			c = '_';
	}
	return out;
}

static QString UniquePath(const QString &dir, const QString &base, const QString &ext)
{
	QString p = dir + "/" + base + "." + ext;
	if (!QFileInfo::exists(p))
		return p;
	for (int i = 2; i < 1000; i++) {
		QString cand = QString("%1/%2 (%3).%4").arg(dir, base).arg(i).arg(ext);
		if (!QFileInfo::exists(cand))
			return cand;
	}
	return p;
}

static bool SilentAudioInputCb(void *, uint64_t start_ts, uint64_t, uint64_t *out_ts, uint32_t,
			       struct audio_output_data *)
{
	*out_ts = start_ts;
	return true;
}

/* ---- Separated Audio Writer (runs disk I/O + encoding on its own low-priority thread) ---- */

struct AudioRec {
	OBSSource source;
	QString sourceName;
	QString filePath;
	QString format; /* "wav", "flac", "m4a" */
	int wavBits = 16; /* 16, 24, 32 (float) */
	int aacBitrateKbps = 256;
	bool syncGaps = true;
	uint32_t sampleRate = 48000;
	uint32_t obsChannels = 2;
	uint32_t channels = 2;
	uint64_t sessionStartNs = 0;

	std::mutex mtx;
	std::condition_variable cv;
	std::deque<float> fifo; /* planar-converted-to-interleaved float samples */
	bool hasFirstTs = false;
	uint64_t nextTsNs = 0;
	std::atomic<bool> stopping{false};
	bool callbackAttached = false;
	std::thread thread;

	/* WAV state */
	FILE *wavFile = nullptr;
	uint64_t wavDataBytes = 0;

	/* FFmpeg state (FLAC / M4A) */
	AVFormatContext *fmtCtx = nullptr;
	AVCodecContext *codecCtx = nullptr;
	AVStream *stream = nullptr;
	int64_t pts = 0;

	static void OnAudioData(void *param, obs_source_t *, const struct audio_data *data, bool muted)
	{
		auto *self = static_cast<AudioRec *>(param);
		if (!data || !data->frames || self->stopping.load(std::memory_order_relaxed))
			return;

		uint32_t ch = self->channels;
		uint32_t sr = self->sampleRate;

		std::lock_guard<std::mutex> lock(self->mtx);
		if (self->stopping.load(std::memory_order_relaxed))
			return;

		/* Keep timeline aligned across all separated audio files even when a source was silent */
		if (self->syncGaps) {
			if (!self->hasFirstTs) {
				self->hasFirstTs = true;
				if (data->timestamp > self->sessionStartNs + 50000000ULL) {
					uint64_t leadNs = std::min<uint64_t>(data->timestamp - self->sessionStartNs,
									     10000000000ULL);
					size_t leadFrames = (size_t)util_mul_div64(leadNs, sr, 1000000000ULL);
					self->fifo.insert(self->fifo.end(), leadFrames * ch, 0.0f);
				}
				self->nextTsNs = data->timestamp;
			} else if (data->timestamp > self->nextTsNs + 50000000ULL) {
				uint64_t gapNs = std::min<uint64_t>(data->timestamp - self->nextTsNs, 5000000000ULL);
				size_t gapFrames = (size_t)util_mul_div64(gapNs, sr, 1000000000ULL);
				self->fifo.insert(self->fifo.end(), gapFrames * ch, 0.0f);
			}
			self->nextTsNs = data->timestamp + util_mul_div64(data->frames, 1000000000ULL, sr);
		}

		/* Cap buffer at ~10 seconds to prevent unbounded RAM growth if disk stalls */
		size_t maxSamples = (size_t)sr * ch * 10;
		if (self->fifo.size() + (size_t)data->frames * ch > maxSamples)
			return;

		if (muted) {
			self->fifo.insert(self->fifo.end(), (size_t)data->frames * ch, 0.0f);
		} else {
			/* OBS source audio capture callbacks deliver AUDIO_FORMAT_FLOAT_PLANAR */
			size_t oldSize = self->fifo.size();
			self->fifo.resize(oldSize + (size_t)data->frames * ch);
			uint32_t srcCh = self->obsChannels;
			for (uint32_t i = 0; i < data->frames; i++) {
				if (ch == 1 && srcCh > 1) {
					float sum = 0.0f;
					for (uint32_t c = 0; c < srcCh; c++) {
						const float *plane = reinterpret_cast<const float *>(data->data[c]);
						sum += plane ? plane[i] : 0.0f;
					}
					self->fifo[oldSize + i] = sum / (float)srcCh;
				} else {
					for (uint32_t c = 0; c < ch; c++) {
						const float *plane =
							c < srcCh ? reinterpret_cast<const float *>(data->data[c])
								  : reinterpret_cast<const float *>(data->data[0]);
						self->fifo[oldSize + i * ch + c] = plane ? plane[i] : 0.0f;
					}
				}
			}
		}
		self->cv.notify_one();
	}

	bool OpenWav()
	{
		wavFile = os_fopen(filePath.toUtf8().constData(), "wb");
		if (!wavFile) {
			blog(LOG_WARNING, "[myobs] multi-record: failed to open WAV '%s'",
			     filePath.toUtf8().constData());
			return false;
		}
		uint8_t hdr[44] = {};
		uint16_t bitsPerSample = (uint16_t)(wavBits == 32 ? 32 : (wavBits == 24 ? 24 : 16));
		uint16_t blockAlign = (uint16_t)(channels * (bitsPerSample / 8));
		uint32_t byteRate = sampleRate * blockAlign;
		uint16_t audioFmt = (bitsPerSample == 32) ? 3 : 1; /* 3 = IEEE float, 1 = PCM */
		uint32_t fmtSize = 16;
		uint16_t ch16 = (uint16_t)channels;

		memcpy(hdr + 0, "RIFF", 4);
		memcpy(hdr + 8, "WAVE", 4);
		memcpy(hdr + 12, "fmt ", 4);
		memcpy(hdr + 16, &fmtSize, 4);
		memcpy(hdr + 20, &audioFmt, 2);
		memcpy(hdr + 22, &ch16, 2);
		memcpy(hdr + 24, &sampleRate, 4);
		memcpy(hdr + 28, &byteRate, 4);
		memcpy(hdr + 32, &blockAlign, 2);
		memcpy(hdr + 34, &bitsPerSample, 2);
		memcpy(hdr + 36, "data", 4);
		fwrite(hdr, 1, 44, wavFile);
		wavDataBytes = 0;
		return true;
	}

	void WriteWavFrames(const float *interleaved, size_t frames)
	{
		if (!wavFile || !frames)
			return;
		size_t n = frames * channels;
		if (wavBits == 32) {
			size_t written = fwrite(interleaved, sizeof(float), n, wavFile);
			wavDataBytes += (uint64_t)written * sizeof(float);
		} else if (wavBits == 24) {
			std::vector<uint8_t> pcm(n * 3);
			for (size_t i = 0; i < n; i++) {
				float v = std::clamp(interleaved[i], -1.0f, 1.0f);
				int32_t s = (int32_t)(v * 8388607.0f);
				pcm[i * 3 + 0] = (uint8_t)(s & 0xFF);
				pcm[i * 3 + 1] = (uint8_t)((s >> 8) & 0xFF);
				pcm[i * 3 + 2] = (uint8_t)((s >> 16) & 0xFF);
			}
			size_t written = fwrite(pcm.data(), 3, n, wavFile);
			wavDataBytes += (uint64_t)written * 3;
		} else {
			std::vector<int16_t> pcm(n);
			for (size_t i = 0; i < n; i++) {
				float v = std::clamp(interleaved[i], -1.0f, 1.0f);
				pcm[i] = (int16_t)(v * 32767.0f);
			}
			size_t written = fwrite(pcm.data(), sizeof(int16_t), n, wavFile);
			wavDataBytes += (uint64_t)written * sizeof(int16_t);
		}
	}

	void CloseWav()
	{
		if (!wavFile)
			return;
		uint32_t data32 = (uint32_t)std::min<uint64_t>(wavDataBytes, 0xFFFFFFFFULL - 36);
		uint32_t riff32 = data32 + 36;
		fseek(wavFile, 4, SEEK_SET);
		fwrite(&riff32, 4, 1, wavFile);
		fseek(wavFile, 40, SEEK_SET);
		fwrite(&data32, 4, 1, wavFile);
		fclose(wavFile);
		wavFile = nullptr;
	}

	bool OpenFfmpeg()
	{
		bool isFlac = (format == "flac");
		const char *muxName = isFlac ? "flac" : "ipod";
		AVCodecID codecId = isFlac ? AV_CODEC_ID_FLAC : AV_CODEC_ID_AAC;

		if (avformat_alloc_output_context2(&fmtCtx, nullptr, muxName, filePath.toUtf8().constData()) < 0 ||
		    !fmtCtx) {
			blog(LOG_WARNING, "[myobs] multi-record: avformat alloc failed for '%s'",
			     filePath.toUtf8().constData());
			return false;
		}
		const AVCodec *codec = avcodec_find_encoder(codecId);
		if (!codec) {
			blog(LOG_WARNING, "[myobs] multi-record: encoder not found for '%s'",
			     format.toUtf8().constData());
			CloseFfmpeg(false);
			return false;
		}
		stream = avformat_new_stream(fmtCtx, nullptr);
		codecCtx = avcodec_alloc_context3(codec);
		if (!stream || !codecCtx) {
			CloseFfmpeg(false);
			return false;
		}
		codecCtx->sample_rate = (int)sampleRate;
		av_channel_layout_default(&codecCtx->ch_layout, (int)channels);
		codecCtx->sample_fmt = isFlac ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_FLTP;
		codecCtx->time_base = AVRational{1, (int)sampleRate};
		if (!isFlac)
			codecCtx->bit_rate = (int64_t)aacBitrateKbps * 1000;
		if (fmtCtx->oformat->flags & AVFMT_GLOBALHEADER)
			codecCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

		if (avcodec_open2(codecCtx, codec, nullptr) < 0) {
			blog(LOG_WARNING, "[myobs] multi-record: avcodec_open2 failed for '%s'",
			     filePath.toUtf8().constData());
			CloseFfmpeg(false);
			return false;
		}
		avcodec_parameters_from_context(stream->codecpar, codecCtx);
		stream->time_base = codecCtx->time_base;

		if (!(fmtCtx->oformat->flags & AVFMT_NOFILE)) {
			if (avio_open(&fmtCtx->pb, filePath.toUtf8().constData(), AVIO_FLAG_WRITE) < 0) {
				blog(LOG_WARNING, "[myobs] multi-record: avio_open failed for '%s'",
				     filePath.toUtf8().constData());
				CloseFfmpeg(false);
				return false;
			}
		}
		if (avformat_write_header(fmtCtx, nullptr) < 0) {
			CloseFfmpeg(false);
			return false;
		}
		pts = 0;
		return true;
	}

	void EncodeFfmpegFrame(const float *interleaved, int nbSamples)
	{
		if (!codecCtx || !fmtCtx || nbSamples <= 0)
			return;
		AVFrame *frame = av_frame_alloc();
		frame->nb_samples = nbSamples;
		frame->format = codecCtx->sample_fmt;
		frame->sample_rate = codecCtx->sample_rate;
		av_channel_layout_copy(&frame->ch_layout, &codecCtx->ch_layout);
		if (av_frame_get_buffer(frame, 0) < 0) {
			av_frame_free(&frame);
			return;
		}
		if (codecCtx->sample_fmt == AV_SAMPLE_FMT_S16) {
			auto *dst = reinterpret_cast<int16_t *>(frame->data[0]);
			for (int i = 0; i < nbSamples * (int)channels; i++) {
				float v = std::clamp(interleaved[i], -1.0f, 1.0f);
				dst[i] = (int16_t)(v * 32767.0f);
			}
		} else {
			/* AV_SAMPLE_FMT_FLTP */
			for (int c = 0; c < (int)channels; c++) {
				auto *dst = reinterpret_cast<float *>(frame->data[c]);
				for (int i = 0; i < nbSamples; i++)
					dst[i] = interleaved[i * channels + c];
			}
		}
		frame->pts = pts;
		pts += nbSamples;

		if (avcodec_send_frame(codecCtx, frame) >= 0) {
			AVPacket *pkt = av_packet_alloc();
			while (avcodec_receive_packet(codecCtx, pkt) >= 0) {
				av_packet_rescale_ts(pkt, codecCtx->time_base, stream->time_base);
				pkt->stream_index = stream->index;
				av_interleaved_write_frame(fmtCtx, pkt);
				av_packet_unref(pkt);
			}
			av_packet_free(&pkt);
		}
		av_frame_free(&frame);
	}

	void CloseFfmpeg(bool writeTrailer)
	{
		if (writeTrailer && codecCtx && fmtCtx) {
			avcodec_send_frame(codecCtx, nullptr);
			AVPacket *pkt = av_packet_alloc();
			while (avcodec_receive_packet(codecCtx, pkt) >= 0) {
				av_packet_rescale_ts(pkt, codecCtx->time_base, stream->time_base);
				pkt->stream_index = stream->index;
				av_interleaved_write_frame(fmtCtx, pkt);
				av_packet_unref(pkt);
			}
			av_packet_free(&pkt);
			av_write_trailer(fmtCtx);
		}
		if (codecCtx)
			avcodec_free_context(&codecCtx);
		if (fmtCtx) {
			if (!(fmtCtx->oformat->flags & AVFMT_NOFILE) && fmtCtx->pb)
				avio_closep(&fmtCtx->pb);
			avformat_free_context(fmtCtx);
			fmtCtx = nullptr;
		}
		stream = nullptr;
	}

	void WriterLoop()
	{
		os_set_thread_name("myobs-arec");
#ifdef _WIN32
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
		const size_t chunkFrames = (format == "wav") ? 2048 : (codecCtx && codecCtx->frame_size > 0 ? (size_t)codecCtx->frame_size : 4096);
		const size_t chunkSamples = chunkFrames * channels;
		std::vector<float> buf(chunkSamples);

		for (;;) {
			size_t avail = 0;
			{
				std::unique_lock<std::mutex> lock(mtx);
				cv.wait(lock, [&]() {
					return stopping.load(std::memory_order_relaxed) || fifo.size() >= chunkSamples;
				});
				if (fifo.size() >= chunkSamples) {
					for (size_t i = 0; i < chunkSamples; i++) {
						buf[i] = fifo.front();
						fifo.pop_front();
					}
					avail = chunkFrames;
				} else if (stopping.load(std::memory_order_relaxed)) {
					if (fifo.empty())
						break;
					size_t remFrames = fifo.size() / channels;
					if (remFrames == 0)
						break;
					for (size_t i = 0; i < remFrames * channels; i++) {
						buf[i] = fifo.front();
						fifo.pop_front();
					}
					avail = remFrames;
				}
			}
			if (avail > 0) {
				if (format == "wav")
					WriteWavFrames(buf.data(), avail);
				else
					EncodeFfmpegFrame(buf.data(), (int)avail);
			}
		}

		if (format == "wav")
			CloseWav();
		else
			CloseFfmpeg(true);
	}

	bool Start(obs_source_t *src, const QString &path, const QString &fmt, int bits, int bitrateKbps,
		   int channelsMode, bool padSync, uint64_t startNs)
	{
		const struct audio_output_info *aoi = audio_output_get_info(obs_get_audio());
		if (!aoi)
			return false;
		source = src;
		sourceName = QString::fromUtf8(obs_source_get_name(src));
		filePath = path;
		format = fmt;
		wavBits = bits;
		aacBitrateKbps = bitrateKbps;
		syncGaps = padSync;
		sampleRate = aoi->samples_per_sec ? aoi->samples_per_sec : 48000;
		obsChannels = get_audio_channels(aoi->speakers);
		if (!obsChannels)
			obsChannels = 2;
		channels = (channelsMode == 1) ? 1 : (channelsMode == 2 ? 2 : obsChannels);
		sessionStartNs = startNs;

		bool ok = (format == "wav") ? OpenWav() : OpenFfmpeg();
		if (!ok)
			return false;

		thread = std::thread(&AudioRec::WriterLoop, this);
		obs_source_add_audio_capture_callback(src, OnAudioData, this);
		callbackAttached = true;
		blog(LOG_INFO, "[myobs] multi-record audio: '%s' -> %s (%u Hz, %u ch, %s)",
		     sourceName.toUtf8().constData(), filePath.toUtf8().constData(), sampleRate, channels,
		     format.toUtf8().constData());
		return true;
	}

	void Stop()
	{
		if (callbackAttached && source) {
			obs_source_remove_audio_capture_callback(source, OnAudioData, this);
			callbackAttached = false;
		}
		{
			std::lock_guard<std::mutex> lock(mtx);
			stopping.store(true, std::memory_order_release);
		}
		cv.notify_all();
		if (thread.joinable())
			thread.join();
		source = nullptr;
	}

	~AudioRec() { Stop(); }
};

/* ---- Video Source / Scene Recording ---- */

struct VideoRec : std::enable_shared_from_this<VideoRec> {
	QString sourceName;
	QString filePath;
	obs_view_t *view = nullptr;
	video_t *video = nullptr;
	obs_encoder_t *venc = nullptr;
	obs_encoder_t *aenc = nullptr;
	obs_output_t *out = nullptr;
	std::function<void(VideoRec *)> onStopped;

	void Teardown()
	{
		if (out) {
			signal_handler_t *sh = obs_output_get_signal_handler(out);
			signal_handler_disconnect(sh, "stop", OnOutputStopped, this);
			obs_output_release(out);
			out = nullptr;
		}
		obs_encoder_release(venc);
		obs_encoder_release(aenc);
		venc = nullptr;
		aenc = nullptr;
		if (view) {
			obs_view_remove(view);
			obs_view_set_source(view, 0, nullptr);
			obs_view_destroy(view);
			view = nullptr;
			video = nullptr;
		}
	}

	static void OnOutputStopped(void *data, calldata_t *)
	{
		auto *self = static_cast<VideoRec *>(data);
		if (self->onStopped)
			self->onStopped(self);
	}

	bool Start(obs_source_t *src, const QString &path, const QString &encId, const QString &rc, int cq,
		   int bitrateKbps, const QString &presetMode, int keyintSec, uint32_t maxHeight, int audioTrack,
		   audio_t *silentAudio, obs_data_t *customEncSettings = nullptr)
	{
		struct obs_video_info ovi;
		if (!obs_get_video_info(&ovi))
			return false;

		sourceName = QString::fromUtf8(obs_source_get_name(src));
		filePath = path;

		uint32_t cx = obs_source_get_width(src);
		uint32_t cy = obs_source_get_height(src);
		if (!cx || !cy) {
			cx = ovi.base_width;
			cy = ovi.base_height;
		}
		cx &= ~1u;
		cy &= ~1u;
		ovi.base_width = cx;
		ovi.base_height = cy;
		if (maxHeight > 0 && cy > maxHeight) {
			ovi.output_height = maxHeight & ~1u;
			ovi.output_width = ((uint32_t)((uint64_t)cx * ovi.output_height / cy)) & ~1u;
			if (!ovi.output_width)
				ovi.output_width = 2;
		} else {
			ovi.output_width = cx;
			ovi.output_height = cy;
		}

		view = obs_view_create();
		obs_view_set_source(view, 0, src);
		video = obs_view_add2(view, &ovi);
		if (!video) {
			Teardown();
			return false;
		}

		QString encName = QString("myobs multirec: %1").arg(sourceName);
		const char *eid = !encId.isEmpty() && EncoderUsable(encId.toUtf8().constData())
					  ? encId.toUtf8().constData()
					  : DefaultEncoder();
		std::string eidStr(eid);

		auto applyEncSettings = [&](obs_data_t *s, const std::string &id) {
			obs_data_set_int(s, "keyint_sec", keyintSec);
			bool isX264 = (id == "obs_x264");
			bool isNvenc = (id.find("nvenc") != std::string::npos);
			if (rc == "CQP") {
				if (isX264) {
					obs_data_set_string(s, "rate_control", "CRF");
					obs_data_set_int(s, "crf", cq);
				} else {
					obs_data_set_string(s, "rate_control", "CQP");
					obs_data_set_int(s, "cqp", cq);
				}
			} else {
				obs_data_set_string(s, "rate_control", rc.toUtf8().constData());
				obs_data_set_int(s, "bitrate", bitrateKbps);
			}
			if (isX264) {
				const char *p = presetMode == "quality" ? "slow"
							: (presetMode == "fast" ? "veryfast" : "medium");
				obs_data_set_string(s, "preset", p);
			} else if (isNvenc) {
				const char *p = presetMode == "quality" ? "p5"
							: (presetMode == "fast" ? "p2" : "p4");
				obs_data_set_string(s, "preset", p);
			}
		};

		OBSDataAutoRelease vs = obs_encoder_defaults(eidStr.c_str());
		if (!vs)
			vs = obs_data_create();
		if (customEncSettings)
			obs_data_apply(vs, customEncSettings);
		else
			applyEncSettings(vs, eidStr);
		venc = obs_video_encoder_create(eidStr.c_str(), encName.toUtf8().constData(), vs, nullptr);
		if (!venc && eidStr != "obs_x264") {
			OBSDataAutoRelease x264s = obs_data_create();
			eidStr = "obs_x264";
			applyEncSettings(x264s, eidStr);
			venc = obs_video_encoder_create("obs_x264", encName.toUtf8().constData(), x264s, nullptr);
		}
		if (!venc) {
			Teardown();
			return false;
		}
		obs_encoder_set_video(venc, video);

		OBSDataAutoRelease as = obs_data_create();
		obs_data_set_int(as, "bitrate", 192);
		if (audioTrack >= 1 && audioTrack <= MAX_AUDIO_MIXES) {
			aenc = obs_audio_encoder_create("ffmpeg_aac", encName.toUtf8().constData(), as,
							(size_t)(audioTrack - 1), nullptr);
			if (aenc)
				obs_encoder_set_audio(aenc, obs_get_audio());
		} else if (silentAudio) {
			aenc = obs_audio_encoder_create("ffmpeg_aac", encName.toUtf8().constData(), as, 0, nullptr);
			if (aenc)
				obs_encoder_set_audio(aenc, silentAudio);
		}

		OBSDataAutoRelease os = obs_data_create();
		obs_data_set_string(os, "path", filePath.toUtf8().constData());
		out = obs_output_create("ffmpeg_muxer", encName.toUtf8().constData(), os, nullptr);
		if (!out) {
			Teardown();
			return false;
		}
		obs_output_set_video_encoder(out, venc);
		if (aenc)
			obs_output_set_audio_encoder(out, aenc, 0);
		signal_handler_connect(obs_output_get_signal_handler(out), "stop", OnOutputStopped, this);

		if (!obs_output_start(out)) {
			const char *err = obs_output_get_last_error(out);
			blog(LOG_WARNING, "[myobs] multi-record video: '%s' failed to start: %s",
			     sourceName.toUtf8().constData(), err ? err : "unknown error");
			Teardown();
			return false;
		}
		blog(LOG_INFO, "[myobs] multi-record video: '%s' -> %s (%ux%u, %s, %d kbps)",
		     sourceName.toUtf8().constData(), filePath.toUtf8().constData(), cx, cy, eidStr.c_str(),
		     bitrateKbps);
		return true;
	}

	void RequestStop()
	{
		if (out && obs_output_active(out))
			obs_output_stop(out);
		else
			Teardown();
	}

	~VideoRec() { Teardown(); }
};

class MultiRecordWidget;
static QPointer<MultiRecordWidget> multiRecInstance;

class MultiRecordWidget : public QWidget {
public:
	OBSBasic *main = nullptr;
	QListWidget *videoList = nullptr;
	QListWidget *audioList = nullptr;
	QCheckBox *followMain = nullptr;
	QCheckBox *useSubfolder = nullptr;
	QCheckBox *separateVA = nullptr;
	QLineEdit *sessionNameEdit = nullptr;
	QLineEdit *folderEdit = nullptr;
	QLineEdit *videoFolderEdit = nullptr;
	QLineEdit *audioFolderEdit = nullptr;
	QCheckBox *useOutputSettings = nullptr;
	QComboBox *videoFmt = nullptr;
	QComboBox *videoEnc = nullptr;
	QComboBox *videoRc = nullptr;
	QSpinBox *videoCq = nullptr;
	QSpinBox *videoBitrate = nullptr;
	QComboBox *videoPreset = nullptr;
	QSpinBox *videoKeyint = nullptr;
	QComboBox *videoScale = nullptr;
	QComboBox *videoAudio = nullptr;
	QComboBox *audioFmt = nullptr;
	QComboBox *audioWavBits = nullptr;
	QComboBox *audioBitrate = nullptr;
	QComboBox *audioChannels = nullptr;
	QCheckBox *audioSyncGaps = nullptr;
	QPushButton *startStopBtn = nullptr;
	QPushButton *openFolderBtn = nullptr;
	QLabel *statusLabel = nullptr;

	obs_hotkey_pair_id hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;
	bool active = false;
	uint64_t startTimeMs = 0;
	QString lastSessionDir;
	QTimer *elapsedTimer = nullptr;
	QTimer *refreshTimer = nullptr;

	audio_t *silentAudio = nullptr;
	std::vector<std::shared_ptr<VideoRec>> videoRecs;
	std::vector<std::shared_ptr<VideoRec>> drainingVideos;
	std::vector<std::unique_ptr<AudioRec>> audioRecs;

	MultiRecordWidget(OBSBasic *m, QWidget *parent = nullptr) : QWidget(parent), main(m)
	{
		auto *outer = new QVBoxLayout(this);
		outer->setContentsMargins(6, 6, 6, 6);
		outer->setSpacing(6);

		auto *tabs = new QTabWidget(this);

		/* ---- Tab 1: Sources & Session ---- */
		auto *recScroll = new QScrollArea(tabs);
		recScroll->setWidgetResizable(true);
		recScroll->setFrameShape(QFrame::NoFrame);
		auto *recTab = new QWidget(recScroll);
		auto *lay = new QVBoxLayout(recTab);
		lay->setContentsMargins(4, 6, 4, 4);
		lay->setSpacing(6);

		auto *vBox = new QGroupBox(T("Myobs.MultiRecord.Scenes"), recTab);
		auto *vLay = new QVBoxLayout(vBox);
		vLay->setContentsMargins(6, 6, 6, 6);
		videoList = new QListWidget(vBox);
		videoList->setMaximumHeight(125);
		vLay->addWidget(videoList);
		lay->addWidget(vBox);

		auto *aBox = new QGroupBox(T("Myobs.MultiRecord.Audio"), recTab);
		auto *aLay = new QVBoxLayout(aBox);
		aLay->setContentsMargins(6, 6, 6, 6);
		audioList = new QListWidget(aBox);
		audioList->setMaximumHeight(125);
		aLay->addWidget(audioList);
		lay->addWidget(aBox);

		auto *listBtnRow = new QHBoxLayout();
		auto *refreshBtn = new QPushButton(T("Myobs.MultiRecord.Refresh"), recTab);
		connect(refreshBtn, &QPushButton::clicked, this, [this]() { RefreshLists(); });
		auto *addAppBtn = new QPushButton(T("Myobs.MultiRecord.AddAppAudio"), recTab);
		connect(addAppBtn, &QPushButton::clicked, this, [this]() { ShowAddAppAudioDialog(); });
		listBtnRow->addWidget(refreshBtn);
		listBtnRow->addWidget(addAppBtn, 1);
		lay->addLayout(listBtnRow);

		auto *sessForm = new QFormLayout();
		sessForm->setContentsMargins(0, 2, 0, 2);
		sessionNameEdit = new QLineEdit(recTab);
		sessionNameEdit->setPlaceholderText(T("Myobs.MultiRecord.SessionNamePlaceholder"));
		sessForm->addRow(T("Myobs.MultiRecord.SessionName"), sessionNameEdit);

		auto addFolderRow = [&](QWidget *parentW, QFormLayout *targetForm, const QString &label,
					const QString &placeholder, QLineEdit *&edit) {
			auto *row = new QHBoxLayout();
			edit = new QLineEdit(parentW);
			edit->setPlaceholderText(placeholder);
			auto *browse = new QPushButton(T("Myobs.MultiRecord.Browse"), parentW);
			connect(browse, &QPushButton::clicked, this, [this, label, edit]() {
				QString dir = QFileDialog::getExistingDirectory(this, label, edit->text());
				if (!dir.isEmpty())
					edit->setText(dir);
			});
			row->addWidget(edit, 1);
			row->addWidget(browse);
			targetForm->addRow(label, row);
		};
		addFolderRow(recTab, sessForm, T("Myobs.MultiRecord.Folder"), T("Myobs.MultiRecord.FolderPlaceholder"),
			     folderEdit);
		lay->addLayout(sessForm);

		followMain = new QCheckBox(T("Myobs.MultiRecord.FollowMain"), recTab);
		useSubfolder = new QCheckBox(T("Myobs.MultiRecord.Subfolder"), recTab);
		useSubfolder->setChecked(true);
		separateVA = new QCheckBox(T("Myobs.MultiRecord.SeparateVA"), recTab);
		separateVA->setChecked(true);
		lay->addWidget(followMain);
		lay->addWidget(useSubfolder);
		lay->addWidget(separateVA);
		lay->addStretch(1);
		recScroll->setWidget(recTab);
		tabs->addTab(recScroll, T("Myobs.MultiRecord.Tab.Record"));

		/* ---- Tab 2: Video Settings ---- */
		auto *vidScroll = new QScrollArea(tabs);
		vidScroll->setWidgetResizable(true);
		vidScroll->setFrameShape(QFrame::NoFrame);
		auto *vidTab = new QWidget(vidScroll);
		auto *vForm = new QFormLayout(vidTab);
		vForm->setContentsMargins(6, 8, 6, 6);
		vForm->setSpacing(6);

		useOutputSettings = new QCheckBox(T("Myobs.MultiRecord.UseOutputSettings"), vidTab);
		useOutputSettings->setChecked(true);
		vForm->addRow(QString(), useOutputSettings);

		videoFmt = new QComboBox(vidTab);
		videoFmt->addItem("MKV", "mkv");
		videoFmt->addItem("MP4", "mp4");
		videoFmt->addItem("MOV", "mov");
		vForm->addRow(T("Myobs.MultiRecord.VideoFormat"), videoFmt);

		videoEnc = new QComboBox(vidTab);
		const char *eid = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &eid); i++) {
			if (obs_get_encoder_type(eid) != OBS_ENCODER_VIDEO)
				continue;
			if (obs_get_encoder_caps(eid) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
				continue;
			videoEnc->addItem(QString::fromUtf8(obs_encoder_get_display_name(eid)),
					  QString::fromUtf8(eid));
		}
		int defIdx = videoEnc->findData(QString::fromUtf8(DefaultEncoder()));
		if (defIdx >= 0)
			videoEnc->setCurrentIndex(defIdx);
		vForm->addRow(T("Myobs.MultiRecord.VideoEncoder"), videoEnc);

		videoRc = new QComboBox(vidTab);
		videoRc->addItem("CQP / CRF", "CQP");
		videoRc->addItem("CBR", "CBR");
		videoRc->addItem("VBR", "VBR");
		vForm->addRow(T("Myobs.MultiRecord.RateControl"), videoRc);

		videoCq = new QSpinBox(vidTab);
		videoCq->setRange(12, 34);
		videoCq->setValue(18);
		vForm->addRow(T("Myobs.MultiRecord.CQ"), videoCq);

		videoBitrate = new QSpinBox(vidTab);
		videoBitrate->setRange(1000, 150000);
		videoBitrate->setSingleStep(1000);
		videoBitrate->setValue(16000);
		videoBitrate->setSuffix(" kbps");
		vForm->addRow(T("Myobs.MultiRecord.VideoBitrate"), videoBitrate);

		auto updateRcVis = [this]() {
			bool isCq = videoRc->currentData().toString() == "CQP";
			videoCq->setEnabled(isCq);
			videoBitrate->setEnabled(!isCq);
		};
		connect(videoRc, &QComboBox::currentIndexChanged, this, [updateRcVis]() { updateRcVis(); });
		updateRcVis();

		videoPreset = new QComboBox(vidTab);
		videoPreset->addItem(T("Myobs.MultiRecord.Preset.Quality"), "quality");
		videoPreset->addItem(T("Myobs.MultiRecord.Preset.Balanced"), "balanced");
		videoPreset->addItem(T("Myobs.MultiRecord.Preset.Fast"), "fast");
		vForm->addRow(T("Myobs.MultiRecord.Preset"), videoPreset);

		videoKeyint = new QSpinBox(vidTab);
		videoKeyint->setRange(1, 10);
		videoKeyint->setValue(2);
		videoKeyint->setSuffix(" s");
		vForm->addRow(T("Myobs.MultiRecord.Keyint"), videoKeyint);

		videoScale = new QComboBox(vidTab);
		videoScale->addItem(T("Myobs.MultiRecord.VideoScale.Native"), 0);
		videoScale->addItem("1080p", 1080);
		videoScale->addItem("720p", 720);
		videoScale->addItem("480p", 480);
		vForm->addRow(T("Myobs.MultiRecord.VideoScale"), videoScale);

		videoAudio = new QComboBox(vidTab);
		videoAudio->addItem(T("Myobs.MultiRecord.VideoAudio.Silent"), 0);
		for (int i = 1; i <= MAX_AUDIO_MIXES; i++)
			videoAudio->addItem(QString(T("Myobs.MultiRecord.VideoAudio.Track")).arg(i), i);
		vForm->addRow(T("Myobs.MultiRecord.VideoAudio"), videoAudio);

		auto updateOutSettingsVis = [this, updateRcVis]() {
			bool custom = !useOutputSettings->isChecked();
			videoFmt->setEnabled(custom);
			videoEnc->setEnabled(custom);
			videoRc->setEnabled(custom);
			videoPreset->setEnabled(custom);
			videoKeyint->setEnabled(custom);
			videoScale->setEnabled(custom);
			if (custom) {
				updateRcVis();
			} else {
				videoCq->setEnabled(false);
				videoBitrate->setEnabled(false);
			}
		};
		connect(useOutputSettings, &QCheckBox::toggled, this, [updateOutSettingsVis]() { updateOutSettingsVis(); });
		updateOutSettingsVis();

		addFolderRow(vidTab, vForm, T("Myobs.MultiRecord.VideoFolder"),
			     T("Myobs.MultiRecord.VideoFolderPlaceholder"), videoFolderEdit);
		vidScroll->setWidget(vidTab);
		tabs->addTab(vidScroll, T("Myobs.MultiRecord.Tab.Video"));

		/* ---- Tab 3: Audio Settings ---- */
		auto *audScroll = new QScrollArea(tabs);
		audScroll->setWidgetResizable(true);
		audScroll->setFrameShape(QFrame::NoFrame);
		auto *audTab = new QWidget(audScroll);
		auto *aForm = new QFormLayout(audTab);
		aForm->setContentsMargins(6, 8, 6, 6);
		aForm->setSpacing(6);

		audioFmt = new QComboBox(audTab);
		audioFmt->addItem(T("Myobs.MultiRecord.AudioFormat.Wav"), "wav");
		audioFmt->addItem(T("Myobs.MultiRecord.AudioFormat.Flac"), "flac");
		audioFmt->addItem(T("Myobs.MultiRecord.AudioFormat.M4a"), "m4a");
		aForm->addRow(T("Myobs.MultiRecord.AudioFormat"), audioFmt);

		audioWavBits = new QComboBox(audTab);
		audioWavBits->addItem(T("Myobs.MultiRecord.WavDepth.16"), 16);
		audioWavBits->addItem(T("Myobs.MultiRecord.WavDepth.24"), 24);
		audioWavBits->addItem(T("Myobs.MultiRecord.WavDepth.32f"), 32);
		aForm->addRow(T("Myobs.MultiRecord.WavDepth"), audioWavBits);

		audioBitrate = new QComboBox(audTab);
		audioBitrate->addItem("128 kbps", 128);
		audioBitrate->addItem("192 kbps", 192);
		audioBitrate->addItem("256 kbps", 256);
		audioBitrate->addItem("320 kbps", 320);
		audioBitrate->setCurrentIndex(2);
		aForm->addRow(T("Myobs.MultiRecord.AudioBitrate"), audioBitrate);

		auto updateAudVis = [this]() {
			QString f = audioFmt->currentData().toString();
			audioWavBits->setEnabled(f == "wav");
			audioBitrate->setEnabled(f == "m4a");
		};
		connect(audioFmt, &QComboBox::currentIndexChanged, this, [updateAudVis]() { updateAudVis(); });
		updateAudVis();

		audioChannels = new QComboBox(audTab);
		audioChannels->addItem(T("Myobs.MultiRecord.AudioChannels.Obs"), 0);
		audioChannels->addItem(T("Myobs.MultiRecord.AudioChannels.Mono"), 1);
		audioChannels->addItem(T("Myobs.MultiRecord.AudioChannels.Stereo"), 2);
		aForm->addRow(T("Myobs.MultiRecord.AudioChannels"), audioChannels);

		audioSyncGaps = new QCheckBox(T("Myobs.MultiRecord.SyncGaps"), audTab);
		audioSyncGaps->setChecked(true);
		aForm->addRow(QString(), audioSyncGaps);

		addFolderRow(audTab, aForm, T("Myobs.MultiRecord.AudioFolder"),
			     T("Myobs.MultiRecord.AudioFolderPlaceholder"), audioFolderEdit);
		audScroll->setWidget(audTab);
		tabs->addTab(audScroll, T("Myobs.MultiRecord.Tab.Audio"));

		outer->addWidget(tabs, 1);

		/* Pinned bottom controls */
		auto *btnRow = new QHBoxLayout();
		startStopBtn = new QPushButton(T("Myobs.MultiRecord.Start"), this);
		openFolderBtn = new QPushButton(T("Myobs.MultiRecord.OpenFolder"), this);
		connect(startStopBtn, &QPushButton::clicked, this, [this]() {
			if (active)
				StopAll();
			else
				StartAll();
		});
		connect(openFolderBtn, &QPushButton::clicked, this, [this]() {
			QString dir = !lastSessionDir.isEmpty() ? lastSessionDir : BaseFolder();
			QDir().mkpath(dir);
			QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
		});
		btnRow->addWidget(startStopBtn, 1);
		btnRow->addWidget(openFolderBtn);
		outer->addLayout(btnRow);

		statusLabel = new QLabel(T("Myobs.MultiRecord.Ready"), this);
		statusLabel->setWordWrap(true);
		outer->addWidget(statusLabel);

		elapsedTimer = new QTimer(this);
		elapsedTimer->setInterval(1000);
		connect(elapsedTimer, &QTimer::timeout, this, [this]() { UpdateStatus(); });

		refreshTimer = new QTimer(this);
		refreshTimer->setSingleShot(true);
		refreshTimer->setInterval(150);
		connect(refreshTimer, &QTimer::timeout, this, [this]() { RefreshLists(); });

		signal_handler_t *sh = obs_get_signal_handler();
		signal_handler_connect(sh, "source_create", OnSourceSignal, this);
		signal_handler_connect(sh, "source_destroy", OnSourceSignal, this);
		signal_handler_connect(sh, "source_rename", OnSourceSignal, this);

		obs_frontend_add_event_callback(OnFrontendEvent, this);
		RefreshLists();

		if (!qEnvironmentVariableIsEmpty("MYOBS_MULTIREC_SMOKE")) {
			QTimer::singleShot(1500, this, [this]() {
				RefreshLists();
				if (qEnvironmentVariable("MYOBS_MULTIREC_SMOKE") == "x264") {
					int idx = videoEnc->findData("obs_x264");
					if (idx >= 0)
						videoEnc->setCurrentIndex(idx);
				}
				if (videoList->count() > 0)
					videoList->item(0)->setCheckState(Qt::Checked);
				if (audioList->count() > 0)
					audioList->item(0)->setCheckState(Qt::Checked);
				StartAll();
			});
			QTimer::singleShot(5000, this, [this]() { StopAll(false); });
		}
	}

	~MultiRecordWidget() override
	{
		signal_handler_t *sh = obs_get_signal_handler();
		signal_handler_disconnect(sh, "source_create", OnSourceSignal, this);
		signal_handler_disconnect(sh, "source_destroy", OnSourceSignal, this);
		signal_handler_disconnect(sh, "source_rename", OnSourceSignal, this);
		obs_frontend_remove_event_callback(OnFrontendEvent, this);
		ForceStopAndDrain(2500);
	}

	static void OnSourceSignal(void *data, calldata_t *)
	{
		auto *self = static_cast<MultiRecordWidget *>(data);
		QMetaObject::invokeMethod(
			self,
			[self]() {
				if (!self->active && self->refreshTimer)
					self->refreshTimer->start();
			},
			Qt::QueuedConnection);
	}

	static void OnFrontendEvent(enum obs_frontend_event event, void *data)
	{
		auto *self = static_cast<MultiRecordWidget *>(data);
		switch (event) {
		case OBS_FRONTEND_EVENT_RECORDING_STARTED:
			if (self->followMain->isChecked() && !self->active)
				self->StartAll();
			break;
		case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
		case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
			if (self->followMain->isChecked() && self->active)
				self->StopAll();
			break;
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		case OBS_FRONTEND_EVENT_EXIT:
			self->ForceStopAndDrain(3000);
			break;
		case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
			self->RefreshLists();
			break;
		default:
			break;
		}
	}

	QString BaseFolder() const
	{
		QString f = folderEdit->text().trimmed();
		if (!f.isEmpty())
			return QDir::fromNativeSeparators(f);
		char *rec = obs_frontend_get_current_record_output_path();
		QString out = rec ? QString::fromUtf8(rec) : QDir::homePath();
		bfree(rec);
		return QDir::fromNativeSeparators(out);
	}

	QStringList CheckedNames(QListWidget *lw) const
	{
		QStringList out;
		for (int i = 0; i < lw->count(); i++) {
			QListWidgetItem *it = lw->item(i);
			if (it->checkState() == Qt::Checked)
				out << it->data(Qt::UserRole).toString();
		}
		return out;
	}

	void ApplyChecked(QListWidget *lw, const QStringList &names)
	{
		for (int i = 0; i < lw->count(); i++) {
			QListWidgetItem *it = lw->item(i);
			QString n = it->data(Qt::UserRole).toString();
			it->setCheckState(names.contains(n) ? Qt::Checked : Qt::Unchecked);
		}
	}

	void RefreshLists()
	{
		QStringList prevV = CheckedNames(videoList);
		QStringList prevA = CheckedNames(audioList);
		videoList->clear();
		audioList->clear();

		struct EnumCtx {
			QListWidget *vList;
			QListWidget *aList;
			QStringList prevV;
			QStringList prevA;
		} ctx{videoList, audioList, prevV, prevA};

		obs_enum_scenes(
			[](void *p, obs_source_t *src) {
				auto *c = static_cast<EnumCtx *>(p);
				QString name = QString::fromUtf8(obs_source_get_name(src));
				auto *it = new QListWidgetItem(QString("[Scene] %1").arg(name), c->vList);
				it->setData(Qt::UserRole, name);
				it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
				it->setCheckState(c->prevV.contains(name) ? Qt::Checked : Qt::Unchecked);
				return true;
			},
			&ctx);

		obs_enum_sources(
			[](void *p, obs_source_t *src) {
				auto *c = static_cast<EnumCtx *>(p);
				uint32_t flags = obs_source_get_output_flags(src);
				QString name = QString::fromUtf8(obs_source_get_name(src));
				if (flags & OBS_SOURCE_VIDEO) {
					auto *it = new QListWidgetItem(name, c->vList);
					it->setData(Qt::UserRole, name);
					it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
					it->setCheckState(c->prevV.contains(name) ? Qt::Checked : Qt::Unchecked);
				}
				if (flags & OBS_SOURCE_AUDIO) {
					auto *it = new QListWidgetItem(name, c->aList);
					it->setData(Qt::UserRole, name);
					it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
					it->setCheckState(c->prevA.contains(name) ? Qt::Checked : Qt::Unchecked);
				}
				return true;
			},
			&ctx);
	}

	void ShowAddAppAudioDialog()
	{
		obs_properties_t *props = obs_get_source_properties("wasapi_process_output_capture");
		if (!props)
			return;
		obs_property_t *winProp = obs_properties_get(props, "window");

		QDialog dlg(main);
		dlg.setWindowTitle(T("Myobs.MultiRecord.AddAppAudio.Title"));
		dlg.resize(440, 380);
		auto *lay = new QVBoxLayout(&dlg);

		auto *search = new QLineEdit(&dlg);
		search->setPlaceholderText(T("Myobs.MultiRecord.AddAppAudio.Search"));
		lay->addWidget(search);

		auto *list = new QListWidget(&dlg);
		size_t count = winProp ? obs_property_list_item_count(winProp) : 0;
		for (size_t i = 0; i < count; i++) {
			const char *label = obs_property_list_item_name(winProp, i);
			const char *val = obs_property_list_item_string(winProp, i);
			if (!val || !*val)
				continue;
			auto *it = new QListWidgetItem(QString::fromUtf8(label ? label : val), list);
			it->setData(Qt::UserRole, QString::fromUtf8(val));
			it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
			it->setCheckState(Qt::Unchecked);
		}
		obs_properties_destroy(props);

		if (list->count() == 0) {
			auto *it = new QListWidgetItem(T("Myobs.MultiRecord.AddAppAudio.None"), list);
			it->setFlags(Qt::NoItemFlags);
		}
		lay->addWidget(list, 1);

		connect(search, &QLineEdit::textChanged, list, [list](const QString &q) {
			for (int i = 0; i < list->count(); i++) {
				QListWidgetItem *it = list->item(i);
				it->setHidden(!q.isEmpty() && !it->text().contains(q, Qt::CaseInsensitive));
			}
		});

		auto *alsoCheck = new QCheckBox(T("Myobs.MultiRecord.AddAppAudio.AlsoSelect"), &dlg);
		alsoCheck->setChecked(true);
		lay->addWidget(alsoCheck);

		auto *btns = new QDialogButtonBox(&dlg);
		auto *addBtn = btns->addButton(T("Myobs.MultiRecord.AddAppAudio.Add"), QDialogButtonBox::AcceptRole);
		btns->addButton(QDialogButtonBox::Cancel);
		connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
		connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
		Q_UNUSED(addBtn);
		lay->addWidget(btns);

		if (dlg.exec() != QDialog::Accepted)
			return;

		OBSSourceAutoRelease sceneSrc = obs_frontend_get_current_scene();
		obs_scene_t *scene = sceneSrc ? obs_scene_from_source(sceneSrc) : nullptr;
		if (!scene)
			return;

		QStringList addedNames;
		for (int i = 0; i < list->count(); i++) {
			QListWidgetItem *it = list->item(i);
			if (it->checkState() != Qt::Checked)
				continue;
			QString winVal = it->data(Qt::UserRole).toString();
			if (winVal.isEmpty())
				continue;

			/* Derive a clean name like "Spotify" from "[Spotify.exe]: Spotify Free" */
			QString base = it->text();
			if (base.startsWith('[')) {
				int close = base.indexOf(']');
				if (close > 1) {
					base = base.mid(1, close - 1);
					if (base.endsWith(".exe", Qt::CaseInsensitive))
						base.chop(4);
				}
			}
			base = base.trimmed();
			if (base.isEmpty())
				base = "App Audio";

			QString unique = base;
			for (int n = 2; n < 1000; n++) {
				OBSSourceAutoRelease existing = obs_get_source_by_name(unique.toUtf8().constData());
				if (!existing)
					break;
				unique = QString("%1 %2").arg(base).arg(n);
			}

			OBSDataAutoRelease settings = obs_data_create();
			obs_data_set_string(settings, "window", winVal.toUtf8().constData());
			OBSSourceAutoRelease src = obs_source_create("wasapi_process_output_capture",
								     unique.toUtf8().constData(), settings, nullptr);
			if (src) {
				obs_scene_add(scene, src);
				addedNames << unique;
			}
		}

		if (!addedNames.isEmpty()) {
			RefreshLists();
			if (alsoCheck->isChecked()) {
				for (int i = 0; i < audioList->count(); i++) {
					QListWidgetItem *it = audioList->item(i);
					if (addedNames.contains(it->data(Qt::UserRole).toString()))
						it->setCheckState(Qt::Checked);
				}
			}
		}
	}

	void StartAll()
	{
		if (active)
			return;
		QStringList vNames = CheckedNames(videoList);
		QStringList aNames = CheckedNames(audioList);
		if (vNames.isEmpty() && aNames.isEmpty()) {
			statusLabel->setText(T("Myobs.MultiRecord.NoneSelected"));
			return;
		}

		QString stamp = QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss");
		QString baseDir = BaseFolder();
		if (baseDir.endsWith('/'))
			baseDir.chop(1);

		QString rawPrefix = sessionNameEdit->text().trimmed();
		QString prefix = rawPrefix.isEmpty() ? QString("multirecord") : SanitizeName(rawPrefix);
		auto nextSessionName = [&](const QString &parentDir) {
			for (int i = 1; i < 100000; i++) {
				QString name = prefix + QString::number(i);
				if (!QFileInfo::exists(parentDir + "/" + name))
					return name;
			}
			return prefix + "_" + stamp;
		};

		QString sessionFolderName = nextSessionName(baseDir);
		QString sessionDir = useSubfolder->isChecked() ? (baseDir + "/" + sessionFolderName) : baseDir;

		auto resolveOutDir = [&](QLineEdit *customEdit, const char *subName) {
			QString custom = customEdit->text().trimmed();
			QString d = custom.isEmpty() ? sessionDir : QDir::fromNativeSeparators(custom);
			if (d.endsWith('/'))
				d.chop(1);
			if (custom.isEmpty() && separateVA->isChecked())
				d += QString("/") + subName;
			else if (!custom.isEmpty() && useSubfolder->isChecked())
				d += "/" + nextSessionName(d);
			QDir().mkpath(d);
			return d;
		};

		QString vDir = vNames.isEmpty() ? QString() : resolveOutDir(videoFolderEdit, "Video");
		QString aDir = aNames.isEmpty() ? QString() : resolveOutDir(audioFolderEdit, "Audio");
		if (useSubfolder->isChecked() && videoFolderEdit->text().trimmed().isEmpty() &&
		    audioFolderEdit->text().trimmed().isEmpty()) {
			QDir().mkpath(sessionDir);
			lastSessionDir = sessionDir;
		} else {
			lastSessionDir = !vDir.isEmpty() ? vDir : aDir;
		}

		uint64_t sessionStartNs = os_gettime_ns();
		int vAudioTrack = videoAudio->currentData().toInt();
		if (vAudioTrack == 0 && !vNames.isEmpty() && !silentAudio) {
			const struct audio_output_info *aoi = audio_output_get_info(obs_get_audio());
			struct audio_output_info sai = {};
			sai.name = "myobs_multirec_silent";
			sai.samples_per_sec = aoi ? aoi->samples_per_sec : 48000;
			sai.format = AUDIO_FORMAT_FLOAT_PLANAR;
			sai.speakers = aoi ? aoi->speakers : SPEAKERS_STEREO;
			sai.input_callback = SilentAudioInputCb;
			audio_output_open(&silentAudio, &sai);
		}

		QString vExt = videoFmt->currentData().toString();
		QString encId = videoEnc->currentData().toString();
		QString rc = videoRc->currentData().toString();
		int cq = videoCq->value();
		int kbps = videoBitrate->value();
		QString presetMode = videoPreset->currentData().toString();
		int keyintSec = videoKeyint->value();
		uint32_t maxH = (uint32_t)videoScale->currentData().toInt();
		OBSDataAutoRelease customEncData = nullptr;

		if (useOutputSettings->isChecked() && main && main->Config()) {
			config_t *cfg = main->Config();
			const char *outMode = config_get_string(cfg, "Output", "Mode");
			bool isAdv = outMode && astrcmpi(outMode, "Advanced") == 0;
			auto mapFmt = [](const char *f) -> QString {
				if (!f || !*f)
					return "mkv";
				QString s = QString::fromUtf8(f).toLower();
				if (s.contains("mp4"))
					return "mp4";
				if (s.contains("mov"))
					return "mov";
				return "mkv";
			};

			if (isAdv) {
				vExt = mapFmt(config_get_string(cfg, "AdvOut", "RecFormat2"));
				const char *recEnc = config_get_string(cfg, "AdvOut", "RecEncoder");
				bool useStream = !recEnc || !*recEnc || strcmp(recEnc, "none") == 0;
				if (useStream)
					recEnc = config_get_string(cfg, "AdvOut", "Encoder");
				if (recEnc && *recEnc)
					encId = QString::fromUtf8(recEnc);
				char *profPath = obs_frontend_get_current_profile_path();
				if (profPath) {
					QString jsonPath = QString::fromUtf8(profPath) + "/" +
							   (useStream ? "streamEncoder.json" : "recordEncoder.json");
					bfree(profPath);
					OBSDataAutoRelease loaded =
						obs_data_create_from_json_file_safe(jsonPath.toUtf8().constData(),
										    "bak");
					if (loaded)
						customEncData = std::move(loaded);
				}
				if (config_get_bool(cfg, "AdvOut", "RecUseRescale")) {
					const char *res = config_get_string(cfg, "AdvOut", "RecRescaleRes");
					if (res && *res) {
						QStringList parts = QString::fromUtf8(res).split('x');
						if (parts.size() == 2)
							maxH = parts[1].toUInt();
					}
				}
			} else {
				vExt = mapFmt(config_get_string(cfg, "SimpleOutput", "RecFormat2"));
				const char *sEnc = config_get_string(cfg, "SimpleOutput", "RecEncoder");
				const char *qual = config_get_string(cfg, "SimpleOutput", "RecQuality");
				bool isStreamQual = qual && strcmp(qual, "Stream") == 0;
				if (isStreamQual)
					sEnc = config_get_string(cfg, "SimpleOutput", "StreamEncoder");
				auto mapSimpleEnc = [](const char *e) -> QString {
					if (!e || !*e)
						return QString::fromUtf8(DefaultEncoder());
					if (strcmp(e, "nvenc") == 0)
						return EncoderUsable("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex"
											   : "ffmpeg_nvenc";
					if (strcmp(e, "nvenc_hevc") == 0)
						return EncoderUsable("obs_nvenc_hevc_tex") ? "obs_nvenc_hevc_tex"
											   : "ffmpeg_hevc_nvenc";
					if (strcmp(e, "nvenc_av1") == 0)
						return EncoderUsable("obs_nvenc_av1_tex") ? "obs_nvenc_av1_tex"
											  : "ffmpeg_av1_nvenc";
					if (strcmp(e, "amd") == 0)
						return "h264_texture_amf";
					if (strcmp(e, "amd_hevc") == 0)
						return "h265_texture_amf";
					if (strcmp(e, "amd_av1") == 0)
						return "av1_texture_amf";
					if (strcmp(e, "qsv") == 0)
						return "obs_qsv11_v2";
					if (strcmp(e, "qsv_av1") == 0)
						return "obs_qsv11_av1";
					return "obs_x264";
				};
				encId = mapSimpleEnc(sEnc);
				bool isX264 = (encId == "obs_x264");
				if (isStreamQual) {
					rc = "CBR";
					int sb = (int)config_get_int(cfg, "SimpleOutput", "VBitrate");
					kbps = sb > 0 ? sb : 6000;
					presetMode = "fast";
				} else if (qual && strcmp(qual, "HQ") == 0) {
					rc = "CQP";
					cq = isX264 ? 16 : 15;
					presetMode = "quality";
				} else if (qual && strcmp(qual, "Lossless") == 0) {
					rc = "CQP";
					cq = 0;
					presetMode = "quality";
				} else {
					/* "Small" (High Quality, Medium File Size) */
					rc = "CQP";
					cq = isX264 ? 23 : 21;
					presetMode = "balanced";
				}
			}
		}
		for (const QString &name : vNames) {
			OBSSourceAutoRelease src = obs_get_source_by_name(name.toUtf8().constData());
			if (!src)
				continue;
			QString base = useSubfolder->isChecked() ? SanitizeName(name)
								 : QString("%1 %2").arg(SanitizeName(name), stamp);
			QString path = UniquePath(vDir, base, vExt);
			auto rec = std::make_shared<VideoRec>();
			QPointer<MultiRecordWidget> selfPtr(this);
			std::weak_ptr<VideoRec> weakRec = rec;
			rec->onStopped = [selfPtr, weakRec](VideoRec *) {
				if (!selfPtr)
					return;
				QMetaObject::invokeMethod(
					selfPtr,
					[selfPtr, weakRec]() {
						if (!selfPtr)
							return;
						auto v = weakRec.lock();
						if (!v)
							return;
						v->Teardown();
						auto eraseFrom = [&](std::vector<std::shared_ptr<VideoRec>> &vec) {
							vec.erase(std::remove(vec.begin(), vec.end(), v), vec.end());
						};
						eraseFrom(selfPtr->drainingVideos);
						eraseFrom(selfPtr->videoRecs);
						if (selfPtr->videoRecs.empty() && selfPtr->drainingVideos.empty() &&
						    selfPtr->silentAudio) {
							audio_output_close(selfPtr->silentAudio);
							selfPtr->silentAudio = nullptr;
						}
					},
					Qt::QueuedConnection);
			};
			if (rec->Start(src, path, encId, rc, cq, kbps, presetMode, keyintSec, maxH, vAudioTrack,
				       silentAudio, customEncData))
				videoRecs.push_back(std::move(rec));
		}

		QString aExt = audioFmt->currentData().toString();
		int wavBits = audioWavBits->currentData().toInt();
		int aBitrate = audioBitrate->currentData().toInt();
		int aChMode = audioChannels->currentData().toInt();
		bool padSync = audioSyncGaps->isChecked();
		for (const QString &name : aNames) {
			OBSSourceAutoRelease src = obs_get_source_by_name(name.toUtf8().constData());
			if (!src)
				continue;
			QString base = useSubfolder->isChecked() ? SanitizeName(name)
								 : QString("%1 %2").arg(SanitizeName(name), stamp);
			QString path = UniquePath(aDir, base, aExt);
			auto rec = std::make_unique<AudioRec>();
			if (rec->Start(src, path, aExt, wavBits, aBitrate, aChMode, padSync, sessionStartNs))
				audioRecs.push_back(std::move(rec));
		}

		if (videoRecs.empty() && audioRecs.empty()) {
			if (silentAudio) {
				audio_output_close(silentAudio);
				silentAudio = nullptr;
			}
			statusLabel->setText(T("Myobs.MultiRecord.Ready"));
			return;
		}

		active = true;
		startTimeMs = os_gettime_ns() / 1000000ULL;
		startStopBtn->setText(T("Myobs.MultiRecord.Stop"));
		videoList->setEnabled(false);
		audioList->setEnabled(false);
		elapsedTimer->start();
		UpdateStatus();
	}

	void StopAll(bool notifyUser = true)
	{
		if (!active && videoRecs.empty() && audioRecs.empty())
			return;
		elapsedTimer->stop();
		size_t count = videoRecs.size() + audioRecs.size();
		QString dir = lastSessionDir;

		audioRecs.clear();
		for (auto &v : videoRecs) {
			if (v->out && obs_output_active(v->out)) {
				v->RequestStop();
				drainingVideos.push_back(std::move(v));
			} else {
				v->Teardown();
			}
		}
		videoRecs.clear();
		if (drainingVideos.empty() && silentAudio) {
			audio_output_close(silentAudio);
			silentAudio = nullptr;
		}

		active = false;
		startStopBtn->setText(T("Myobs.MultiRecord.Start"));
		videoList->setEnabled(true);
		audioList->setEnabled(true);
		statusLabel->setText(T("Myobs.MultiRecord.Ready"));

		if (notifyUser && count > 0 && main)
			Notify(main, QString(T("Myobs.MultiRecord.SavedToast")).arg(count).arg(dir));
	}

	void ForceStopAndDrain(int timeoutMs = 3000)
	{
		StopAll(false);
		uint64_t deadlineMs = os_gettime_ns() / 1000000ULL + (uint64_t)timeoutMs;
		while (!drainingVideos.empty() && (os_gettime_ns() / 1000000ULL) < deadlineMs) {
			QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
			QThread::msleep(20);
		}
		if (!drainingVideos.empty()) {
			for (auto &v : drainingVideos) {
				if (v->out && obs_output_active(v->out))
					obs_output_force_stop(v->out);
				v->Teardown();
			}
			drainingVideos.clear();
		}
		if (silentAudio) {
			audio_output_close(silentAudio);
			silentAudio = nullptr;
		}
	}

	void UpdateStatus()
	{
		if (!active)
			return;
		uint64_t secs = (os_gettime_ns() / 1000000ULL - startTimeMs) / 1000ULL;
		QString t = secs >= 3600 ? QString("%1:%2:%3")
						   .arg(secs / 3600)
						   .arg((secs / 60) % 60, 2, 10, QChar('0'))
						   .arg(secs % 60, 2, 10, QChar('0'))
					 : QString("%1:%2").arg(secs / 60, 2, 10, QChar('0')).arg(secs % 60, 2, 10, QChar('0'));
		statusLabel->setText(QString(T("Myobs.MultiRecord.StatusActive"))
					     .arg(t)
					     .arg(videoRecs.size())
					     .arg(audioRecs.size()));
	}

	void Load(obs_data_t *d)
	{
		if (!d)
			return;
		RefreshLists();

		auto loadArr = [](obs_data_t *obj, const char *key) {
			QStringList out;
			OBSDataArrayAutoRelease arr = obs_data_get_array(obj, key);
			if (!arr)
				return out;
			size_t n = obs_data_array_count(arr);
			for (size_t i = 0; i < n; i++) {
				OBSDataAutoRelease item = obs_data_array_item(arr, i);
				out << QString::fromUtf8(obs_data_get_string(item, "name"));
			}
			return out;
		};
		ApplyChecked(videoList, loadArr(d, "videos"));
		ApplyChecked(audioList, loadArr(d, "audios"));

		followMain->setChecked(obs_data_get_bool(d, "follow_main"));
		if (obs_data_has_user_value(d, "subfolder"))
			useSubfolder->setChecked(obs_data_get_bool(d, "subfolder"));
		if (obs_data_has_user_value(d, "separate_va"))
			separateVA->setChecked(obs_data_get_bool(d, "separate_va"));
		folderEdit->setText(QString::fromUtf8(obs_data_get_string(d, "folder")));
		sessionNameEdit->setText(QString::fromUtf8(obs_data_get_string(d, "session_name")));
		videoFolderEdit->setText(QString::fromUtf8(obs_data_get_string(d, "vfolder")));
		audioFolderEdit->setText(QString::fromUtf8(obs_data_get_string(d, "afolder")));

		auto setCombo = [](QComboBox *cb, const QVariant &val) {
			int idx = cb->findData(val);
			if (idx >= 0)
				cb->setCurrentIndex(idx);
		};
		if (obs_data_has_user_value(d, "use_out_settings"))
			useOutputSettings->setChecked(obs_data_get_bool(d, "use_out_settings"));
		if (obs_data_has_user_value(d, "vfmt"))
			setCombo(videoFmt, QString::fromUtf8(obs_data_get_string(d, "vfmt")));
		if (obs_data_has_user_value(d, "venc"))
			setCombo(videoEnc, QString::fromUtf8(obs_data_get_string(d, "venc")));
		if (obs_data_has_user_value(d, "vrc"))
			setCombo(videoRc, QString::fromUtf8(obs_data_get_string(d, "vrc")));
		if (obs_data_has_user_value(d, "vcq"))
			videoCq->setValue((int)obs_data_get_int(d, "vcq"));
		if (obs_data_has_user_value(d, "vbitrate"))
			videoBitrate->setValue((int)obs_data_get_int(d, "vbitrate"));
		if (obs_data_has_user_value(d, "vpreset"))
			setCombo(videoPreset, QString::fromUtf8(obs_data_get_string(d, "vpreset")));
		if (obs_data_has_user_value(d, "vkeyint"))
			videoKeyint->setValue((int)obs_data_get_int(d, "vkeyint"));
		if (obs_data_has_user_value(d, "vscale"))
			setCombo(videoScale, (int)obs_data_get_int(d, "vscale"));
		if (obs_data_has_user_value(d, "vaudio"))
			setCombo(videoAudio, (int)obs_data_get_int(d, "vaudio"));
		if (obs_data_has_user_value(d, "afmt"))
			setCombo(audioFmt, QString::fromUtf8(obs_data_get_string(d, "afmt")));
		if (obs_data_has_user_value(d, "awavbits"))
			setCombo(audioWavBits, (int)obs_data_get_int(d, "awavbits"));
		if (obs_data_has_user_value(d, "abitrate"))
			setCombo(audioBitrate, (int)obs_data_get_int(d, "abitrate"));
		if (obs_data_has_user_value(d, "achannels"))
			setCombo(audioChannels, (int)obs_data_get_int(d, "achannels"));
		if (obs_data_has_user_value(d, "asyncgaps"))
			audioSyncGaps->setChecked(obs_data_get_bool(d, "asyncgaps"));
	}

	void Save(obs_data_t *d) const
	{
		auto saveArr = [](obs_data_t *obj, const char *key, const QStringList &names) {
			OBSDataArrayAutoRelease arr = obs_data_array_create();
			for (const QString &n : names) {
				OBSDataAutoRelease item = obs_data_create();
				obs_data_set_string(item, "name", n.toUtf8().constData());
				obs_data_array_push_back(arr, item);
			}
			obs_data_set_array(obj, key, arr);
		};
		saveArr(d, "videos", CheckedNames(videoList));
		saveArr(d, "audios", CheckedNames(audioList));
		obs_data_set_bool(d, "follow_main", followMain->isChecked());
		obs_data_set_bool(d, "subfolder", useSubfolder->isChecked());
		obs_data_set_bool(d, "separate_va", separateVA->isChecked());
		obs_data_set_string(d, "folder", folderEdit->text().toUtf8().constData());
		obs_data_set_string(d, "session_name", sessionNameEdit->text().toUtf8().constData());
		obs_data_set_string(d, "vfolder", videoFolderEdit->text().toUtf8().constData());
		obs_data_set_string(d, "afolder", audioFolderEdit->text().toUtf8().constData());
		obs_data_set_bool(d, "use_out_settings", useOutputSettings->isChecked());
		obs_data_set_string(d, "vfmt", videoFmt->currentData().toString().toUtf8().constData());
		obs_data_set_string(d, "venc", videoEnc->currentData().toString().toUtf8().constData());
		obs_data_set_string(d, "vrc", videoRc->currentData().toString().toUtf8().constData());
		obs_data_set_int(d, "vcq", videoCq->value());
		obs_data_set_int(d, "vbitrate", videoBitrate->value());
		obs_data_set_string(d, "vpreset", videoPreset->currentData().toString().toUtf8().constData());
		obs_data_set_int(d, "vkeyint", videoKeyint->value());
		obs_data_set_int(d, "vscale", videoScale->currentData().toInt());
		obs_data_set_int(d, "vaudio", videoAudio->currentData().toInt());
		obs_data_set_string(d, "afmt", audioFmt->currentData().toString().toUtf8().constData());
		obs_data_set_int(d, "awavbits", audioWavBits->currentData().toInt());
		obs_data_set_int(d, "abitrate", audioBitrate->currentData().toInt());
		obs_data_set_int(d, "achannels", audioChannels->currentData().toInt());
		obs_data_set_bool(d, "asyncgaps", audioSyncGaps->isChecked());
	}
};

} // namespace

QDockWidget *CreateMultiRecordDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsMultiRecordDock");
	dock->setWindowTitle(T("Myobs.MultiRecord"));
	auto *w = new MultiRecordWidget(main, dock);
	multiRecInstance = w;
	dock->setWidget(w);
	dock->setMinimumWidth(250);
	dock->setVisible(false);

	/* Also place "+ Add App Audio..." in the Audio Mixer dock so users can capture open programs directly */
	if (Ui::OBSBasic *ui = MyobsBridge::ui(main)) {
		if (QWidget *mixer = ui->mixerDock ? ui->mixerDock->widget() : nullptr) {
			if (auto *ml = qobject_cast<QBoxLayout *>(mixer->layout())) {
				auto *mixBtn = new QPushButton(T("Myobs.MultiRecord.AddAppAudio"), mixer);
				QObject::connect(mixBtn, &QPushButton::clicked, main, [w]() {
					if (w)
						w->ShowAddAppAudioDialog();
				});
				ml->addWidget(mixBtn);
			}
		}
	}

	w->hotkeys = obs_hotkey_pair_register_frontend(
		"myobs_multirec.start", T("Myobs.MultiRecord.Hotkey.Start").toUtf8().constData(),
		"myobs_multirec.stop", T("Myobs.MultiRecord.Hotkey.Stop").toUtf8().constData(),
		[](void *, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !multiRecInstance || multiRecInstance->active)
				return false;
			QMetaObject::invokeMethod(multiRecInstance, []() {
				if (multiRecInstance)
					multiRecInstance->StartAll();
			});
			return true;
		},
		[](void *, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !multiRecInstance || !multiRecInstance->active)
				return false;
			QMetaObject::invokeMethod(multiRecInstance, []() {
				if (multiRecInstance)
					multiRecInstance->StopAll();
			});
			return true;
		},
		nullptr, nullptr);

	const char *hkJson = config_get_string(main->Config(), "Hotkeys", "myobs_multirec");
	if (hkJson) {
		OBSDataAutoRelease d = obs_data_create_from_json(hkJson);
		OBSDataArrayAutoRelease a1 = obs_data_get_array(d, "start");
		OBSDataArrayAutoRelease a2 = obs_data_get_array(d, "stop");
		obs_hotkey_pair_load(w->hotkeys, a1, a2);
	}

	AddCollectionData(
		main, "multi_record",
		[w](obs_data_t *d) {
			if (w)
				w->Load(d);
		},
		[w, main](obs_data_t *d) {
			if (!w)
				return;
			w->Save(d);
			obs_data_array_t *p1 = nullptr;
			obs_data_array_t *p2 = nullptr;
			obs_hotkey_pair_save(w->hotkeys, &p1, &p2);
			OBSDataArrayAutoRelease a1(p1);
			OBSDataArrayAutoRelease a2(p2);
			OBSDataAutoRelease hk = obs_data_create();
			obs_data_set_array(hk, "start", a1);
			obs_data_set_array(hk, "stop", a2);
			config_set_string(main->Config(), "Hotkeys", "myobs_multirec", obs_data_get_json(hk));
		});

	return dock;
}

void MultiRecordTest(const QString &arg)
{
	if (!multiRecInstance)
		return;
	if (arg == "select_all") {
		multiRecInstance->RefreshLists();
		for (int i = 0; i < multiRecInstance->videoList->count(); i++)
			multiRecInstance->videoList->item(i)->setCheckState(Qt::Checked);
		for (int i = 0; i < multiRecInstance->audioList->count(); i++)
			multiRecInstance->audioList->item(i)->setCheckState(Qt::Checked);
	} else if (arg == "start") {
		multiRecInstance->StartAll();
	} else if (arg == "stop") {
		multiRecInstance->StopAll(false);
	} else if (arg == "log") {
		blog(LOG_INFO, "[myobs] multirec test: active=%d videos=%zu audios=%zu dir=%s",
		     multiRecInstance->active ? 1 : 0, multiRecInstance->videoRecs.size(),
		     multiRecInstance->audioRecs.size(), multiRecInstance->lastSessionDir.toUtf8().constData());
	}
}

} // namespace myobs
