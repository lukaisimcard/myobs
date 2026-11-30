/* myobs: audio device auto-reconnect. Windows sometimes gives a device a new id (new USB port,
 * driver update, "2- " renumbering). When a source's device id disappears and a device with the
 * same name shows up, the source is rebound to it and the user is notified. */
#include "Myobs.hpp"

#include <QMap>
#include <QSet>
#include <QRegularExpression>
#include <QTimer>

#include <vector>

using namespace std;

namespace myobs {

static const char *kNameKey = "myobs_device_name";

/* "Microphone (2- USB Audio)" and "Microphone (USB Audio)" are the same device */
static QString Normalize(QString name)
{
	static const QRegularExpression renumber("\\b\\d+- ");
	return name.replace(renumber, "").trimmed().toLower();
}

/* id -> name of the devices a source type can currently see */
static QMap<QString, QString> ListDevices(const char *sourceId)
{
	QMap<QString, QString> out;
	obs_properties_t *props = obs_get_source_properties(sourceId);
	if (!props)
		return out;
	obs_property_t *p = obs_properties_get(props, "device_id");
	size_t count = p ? obs_property_list_item_count(p) : 0;
	for (size_t i = 0; i < count; i++) {
		const char *id = obs_property_list_item_string(p, i);
		const char *name = obs_property_list_item_name(p, i);
		if (id && *id && strcmp(id, "default") != 0)
			out.insert(QString::fromUtf8(id), QString::fromUtf8(name ? name : ""));
	}
	obs_properties_destroy(props);
	return out;
}

static void Check(OBSBasic *main)
{
	static const char *types[] = {"wasapi_input_capture", "wasapi_output_capture"};

	vector<OBSSource> sources;
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			const char *id = obs_source_get_unversioned_id(src);
			if (id && (strcmp(id, "wasapi_input_capture") == 0 || strcmp(id, "wasapi_output_capture") == 0))
				static_cast<vector<OBSSource> *>(param)->push_back(src);
			return true;
		},
		&sources);
	if (sources.empty())
		return;

	for (const char *type : types) {
		QMap<QString, QString> devices;
		bool listed = false;
		QSet<QString> used;
		for (OBSSource &src : sources) {
			if (strcmp(obs_source_get_unversioned_id(src), type) == 0) {
				OBSDataAutoRelease s = obs_source_get_settings(src);
				used.insert(QString::fromUtf8(obs_data_get_string(s, "device_id")));
			}
		}
		for (OBSSource &src : sources) {
			if (strcmp(obs_source_get_unversioned_id(src), type) != 0)
				continue;
			if (!listed) {
				devices = ListDevices(type);
				listed = true;
			}
			if (devices.isEmpty())
				break; /* enumeration failed, do not touch anything */

			OBSDataAutoRelease settings = obs_source_get_settings(src);
			QString id = QString::fromUtf8(obs_data_get_string(settings, "device_id"));
			if (id.isEmpty() || id == "default")
				continue;

			OBSDataAutoRelease priv = obs_source_get_private_settings(src);
			auto found = devices.find(id);
			if (found != devices.end()) {
				/* remember the name while the device is there */
				QByteArray name = found.value().toUtf8();
				if (strcmp(obs_data_get_string(priv, kNameKey), name.constData()) != 0)
					obs_data_set_string(priv, kNameKey, name.constData());
				continue;
			}

			QString known = QString::fromUtf8(obs_data_get_string(priv, kNameKey));
			if (known.isEmpty())
				continue;
			QString want = Normalize(known);
			for (auto it = devices.begin(); it != devices.end(); ++it) {
				if (Normalize(it.value()) != want || used.contains(it.key()))
					continue;
				used.insert(it.key());
				obs_data_set_string(settings, "device_id", it.key().toUtf8().constData());
				obs_source_update(src, settings);
				obs_data_set_string(priv, kNameKey, it.value().toUtf8().constData());
				blog(LOG_INFO, "[myobs] audio reconnect: '%s' %s -> %s", obs_source_get_name(src),
				     id.toUtf8().constData(), it.key().toUtf8().constData());
				Notify(main, QString(T("Myobs.Audio.Reconnected"))
						     .arg(QString::fromUtf8(obs_source_get_name(src)), it.value()));
				break;
			}
		}
	}
}

void InitAudioReconnect(OBSBasic *main)
{
	auto *timer = new QTimer(main);
	timer->setInterval(4000);
	QObject::connect(timer, &QTimer::timeout, main, [main]() { Check(main); });
	timer->start();
}

} // namespace myobs
