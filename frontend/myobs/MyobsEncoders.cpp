/* myobs: encoder helpers shared by Quick Start and the Health dock.
 * Works with both Simple and Advanced output mode. */
#include "Myobs.hpp"

#include <QRegularExpression>

#include <array>

using namespace std;

extern bool EncoderAvailable(const char *encoder);

namespace myobs {

static bool IsSimple(OBSBasic *main)
{
	const char *mode = config_get_string(main->Config(), "Output", "Mode");
	return !mode || astrcmpi(mode, "Advanced") != 0;
}

QString HardwareEncoder()
{
	if (EncoderAvailable("obs_nvenc_h264_tex") || EncoderAvailable("jim_nvenc") || EncoderAvailable("ffmpeg_nvenc"))
		return SIMPLE_ENCODER_NVENC;
	if (EncoderAvailable("h264_texture_amf"))
		return SIMPLE_ENCODER_AMD;
	if (EncoderAvailable("obs_qsv11_v2"))
		return SIMPLE_ENCODER_QSV;
	return {};
}

QString HardwareEncoderLabel(const QString &simpleName)
{
	if (simpleName == SIMPLE_ENCODER_NVENC)
		return "NVIDIA NVENC";
	if (simpleName == SIMPLE_ENCODER_AMD)
		return "AMD AMF";
	if (simpleName == SIMPLE_ENCODER_QSV)
		return "Intel QuickSync";
	return "x264";
}

static const char *AdvancedId(const QString &simpleName)
{
	if (simpleName == SIMPLE_ENCODER_NVENC)
		return EncoderAvailable("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "ffmpeg_nvenc";
	if (simpleName == SIMPLE_ENCODER_AMD)
		return "h264_texture_amf";
	if (simpleName == SIMPLE_ENCODER_QSV)
		return "obs_qsv11_v2";
	return "obs_x264";
}

static string ProfileFile(OBSBasic *main, const char *name)
{
	try {
		return (main->GetCurrentProfile().path / name).u8string();
	} catch (...) {
		return {};
	}
}

static OBSData LoadEncoderJson(OBSBasic *main, const char *name)
{
	string path = ProfileFile(main, name);
	OBSDataAutoRelease data = path.empty() ? nullptr : obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!data)
		data = obs_data_create();
	return data.Get();
}

static void SaveEncoderJson(OBSBasic *main, const char *name, obs_data_t *data)
{
	string path = ProfileFile(main, name);
	if (!path.empty())
		obs_data_save_json_safe(data, path.c_str(), "tmp", "bak");
}

bool UsingSoftwareEncoder(OBSBasic *main)
{
	if (IsSimple(main)) {
		const char *enc = config_get_string(main->Config(), "SimpleOutput", "StreamEncoder");
		return !enc || strncmp(enc, "x264", 4) == 0;
	}
	const char *enc = config_get_string(main->Config(), "AdvOut", "Encoder");
	return !enc || strcmp(enc, "obs_x264") == 0;
}

void ApplyOutputChanges(OBSBasic *main)
{
	config_save_safe(main->Config(), "tmp", nullptr);
	if (!main->Active())
		main->ResetOutputs();
}

QString UseHardwareEncoder(OBSBasic *main, bool forRecording)
{
	QString hw = HardwareEncoder();
	if (hw.isEmpty())
		return {};
	QByteArray hwName = hw.toUtf8();

	if (IsSimple(main)) {
		config_set_string(main->Config(), "SimpleOutput", "StreamEncoder", hwName.constData());
		config_set_string(main->Config(), "SimpleOutput", "RecEncoder", hwName.constData());
		if (forRecording)
			config_set_string(main->Config(), "SimpleOutput", "RecQuality", "Small");
	} else {
		const char *id = AdvancedId(hw);
		int bitrate = StreamBitrate(main);
		config_set_string(main->Config(), "AdvOut", "Encoder", id);
		OBSDataAutoRelease stream = obs_data_create();
		obs_data_set_string(stream, "rate_control", "CBR");
		obs_data_set_int(stream, "bitrate", bitrate);
		SaveEncoderJson(main, "streamEncoder.json", stream);

		const char *recEnc = config_get_string(main->Config(), "AdvOut", "RecEncoder");
		if (recEnc && strcmp(recEnc, "obs_x264") == 0) {
			config_set_string(main->Config(), "AdvOut", "RecEncoder", id);
			OBSDataAutoRelease rec = obs_data_create();
			obs_data_set_string(rec, "rate_control", "CQP");
			obs_data_set_int(rec, "cqp", 20);
			SaveEncoderJson(main, "recordEncoder.json", rec);
		}
	}
	ApplyOutputChanges(main);
	return HardwareEncoderLabel(hw);
}

int StreamBitrate(OBSBasic *main)
{
	if (IsSimple(main))
		return (int)config_get_int(main->Config(), "SimpleOutput", "VBitrate");
	OBSData data = LoadEncoderJson(main, "streamEncoder.json");
	int b = (int)obs_data_get_int(data, "bitrate");
	return b > 0 ? b : 2500;
}

QString SetStreamBitrate(OBSBasic *main, int kbps)
{
	if (IsSimple(main)) {
		config_set_int(main->Config(), "SimpleOutput", "VBitrate", kbps);
		config_save_safe(main->Config(), "tmp", nullptr);
	} else {
		OBSData data = LoadEncoderJson(main, "streamEncoder.json");
		obs_data_set_int(data, "bitrate", kbps);
		SaveEncoderJson(main, "streamEncoder.json", data);
	}

	/* also change the running stream, encoders support live bitrate updates */
	OBSOutputAutoRelease out = obs_frontend_get_streaming_output();
	if (out && obs_output_active(out)) {
		if (obs_encoder_t *enc = obs_output_get_video_encoder(out)) {
			OBSDataAutoRelease s = obs_encoder_get_settings(enc);
			obs_data_set_int(s, "bitrate", kbps);
			obs_encoder_update(enc, s);
		}
	} else if (!main->Active()) {
		main->ResetOutputs();
	}
	return QString("%1 kbps").arg(kbps);
}

/* Returns the next faster preset, or empty if already the fastest / unknown. */
static QString Faster(const QString &preset)
{
	static const array<const char *, 10> x264 = {"placebo", "veryslow", "slower",   "slow",     "medium",
						     "fast",    "faster",   "veryfast", "superfast", "ultrafast"};
	for (size_t i = 0; i + 1 < x264.size(); i++)
		if (preset == x264[i])
			return x264[i + 1];

	static const QRegularExpression nv("^p([2-7])$");
	auto m = nv.match(preset);
	if (m.hasMatch())
		return QString("p%1").arg(m.captured(1).toInt() - 1);

	if (preset == "quality")
		return "balanced";
	if (preset == "balanced")
		return "speed";
	return {};
}

QString FasterPreset(OBSBasic *main)
{
	if (IsSimple(main)) {
		const char *enc = config_get_string(main->Config(), "SimpleOutput", "StreamEncoder");
		const char *key = "Preset";
		if (enc && strncmp(enc, "nvenc", 5) == 0)
			key = "NVENCPreset2";
		else if (enc && strncmp(enc, "amd", 3) == 0)
			key = "AMDPreset";
		else if (enc && strncmp(enc, "x264", 4) != 0)
			return {};
		QString next = Faster(QString::fromUtf8(config_get_string(main->Config(), "SimpleOutput", key)));
		if (next.isEmpty())
			return {};
		config_set_string(main->Config(), "SimpleOutput", key, next.toUtf8().constData());
		ApplyOutputChanges(main);
		return next;
	}

	OBSData data = LoadEncoderJson(main, "streamEncoder.json");
	const char *cur = obs_data_get_string(data, "preset");
	QString next = Faster(QString::fromUtf8(cur && *cur ? cur : "veryfast"));
	if (next.isEmpty())
		return {};
	obs_data_set_string(data, "preset", next.toUtf8().constData());
	SaveEncoderJson(main, "streamEncoder.json", data);
	ApplyOutputChanges(main);
	return next;
}

} // namespace myobs
