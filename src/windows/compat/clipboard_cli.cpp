#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <optional>
#include <vector>

#include <qbuffer.h>
#include <qclipboard.h>
#include <qcoreapplication.h>
#include <qdir.h>
#include <qfile.h>
#include <qfileinfo.h>
#include <qguiapplication.h>
#include <qimage.h>
#include <qimagereader.h>
#include <qlockfile.h>
#include <qmimedata.h>
#include <qprocess.h>
#include <qsavefile.h>
#include <qstringconverter.h>
#include <qstringlist.h>
#include <qt_windows.h>
#include <ole2.h>
#include <qurl.h>

namespace {

constexpr QByteArrayView Magic = "RICEPORT-CLIPHIST 1\n";
constexpr qsizetype PreviewWidth = 100;
constexpr qsizetype MaxItems = 750;
constexpr qsizetype MaxDedupeSearch = 100;
constexpr qint64 PreviewBytes = 1024;
constexpr qint64 FallbackImagePreviewBytes = 64 * 1024;

bool output(const QByteArray& data) {
	return std::fwrite(data.constData(), 1, data.size(), stdout) == static_cast<size_t>(data.size());
}

QByteArray input() {
	QFile stream;
	return stream.open(stdin, QIODevice::ReadOnly) ? stream.readAll() : QByteArray();
}

int fail(const char* tool, const QByteArray& message) {
	std::fprintf(stderr, "%s: %s\n", tool, message.constData());
	return 1;
}

struct Record {
	quint64 id = 0;
	qint64 offset = 0;
	quint32 size = 0;
};

class Database {
public:
	Database(): lock(path() + QStringLiteral(".lock")) { this->lock.setStaleLockTime(30000); }

	static QString path() {
		auto cache = qEnvironmentVariable("XDG_CACHE_HOME");
		if (cache.isEmpty()) cache = qEnvironmentVariable("HOME") + QStringLiteral("/.cache");
		return QDir::cleanPath(cache + QStringLiteral("/cliphist/db"));
	}

	bool open() {
		QDir().mkpath(QFileInfo(path()).absolutePath());
		if (!this->lock.tryLock(10000)) return false;
		this->file.setFileName(path());
		if (!this->file.open(QIODevice::ReadWrite)) return false;
		if (this->file.size() == 0) return this->file.write(Magic.data(), Magic.size()) == Magic.size();
		if (this->file.read(Magic.size()) != Magic) return false;
		while (!this->file.atEnd()) {
			Record record;
			if (this->file.read(reinterpret_cast<char*>(&record.id), sizeof(record.id)) != sizeof(record.id)) break;
			if (this->file.read(reinterpret_cast<char*>(&record.size), sizeof(record.size)) != sizeof(record.size)) break;
			record.offset = this->file.pos();
			if (record.offset + record.size > this->file.size()) break;
			this->records.push_back(record);
			this->file.seek(record.offset + record.size);
		}
		return true;
	}

	QByteArray read(const Record& record, qint64 limit = -1) {
		this->file.seek(record.offset);
		return this->file.read(limit < 0 ? record.size : qMin<qint64>(limit, record.size));
	}

	std::optional<Record> find(quint64 id) const {
		for (const auto& record: this->records) {
			if (record.id == id) return record;
		}
		return std::nullopt;
	}

	bool rewrite(const std::vector<Record>& keep, const QByteArray& append = {}) {
		QSaveFile next(path());
		if (!next.open(QIODevice::WriteOnly)) return false;
		next.write(Magic.data(), Magic.size());
		for (const auto& record: keep) {
			const auto data = this->read(record);
			writeRecord(next, record.id, data);
		}
		if (!append.isNull()) writeRecord(next, this->nextId(), append);
		this->file.close();
		return next.commit();
	}

	bool add(const QByteArray& data) {
		std::vector<Record> keep;
		bool duplicate = false;
		qsizetype searched = 0;
		for (auto it = this->records.rbegin(); it != this->records.rend(); ++it) {
			if (searched++ < MaxDedupeSearch && it->size == static_cast<quint32>(data.size()) && this->read(*it) == data) {
				duplicate = true;
				continue;
			}
			keep.insert(keep.begin(), *it);
		}
		if (static_cast<qsizetype>(keep.size()) >= MaxItems) keep.erase(keep.begin(), keep.end() - (MaxItems - 1));
		if (!duplicate && keep.size() == this->records.size()) {
			this->file.seek(this->file.size());
			return writeRecord(this->file, this->nextId(), data);
		}
		return this->rewrite(keep, data);
	}

	bool remove(const QList<quint64>& ids) {
		std::vector<Record> keep;
		for (const auto& record: this->records) {
			if (!ids.contains(record.id)) keep.push_back(record);
		}
		return keep.size() == this->records.size() || this->rewrite(keep);
	}

	bool removeLast() {
		if (this->records.empty()) return true;
		return this->remove({this->records.back().id});
	}

	std::vector<Record> records;

private:
	quint64 nextId() const { return this->records.empty() ? 1 : this->records.back().id + 1; }

	static bool writeRecord(QIODevice& device, quint64 id, const QByteArray& data) {
		const auto size = static_cast<quint32>(data.size());
		return device.write(reinterpret_cast<const char*>(&id), sizeof(id)) == sizeof(id)
		    && device.write(reinterpret_cast<const char*>(&size), sizeof(size)) == sizeof(size)
		    && device.write(data) == data.size();
	}

	QLockFile lock;
	QFile file;
};

QString sizeText(quint32 size) {
	static const char* units[] = {"B", "KiB", "MiB"};
	double value = size;
	int unit = 0;
	while (value >= 1024 && unit < 2) {
		value /= 1024;
		++unit;
	}
	return QString::number(value, 'f', 0) + u' ' + QString::fromLatin1(units[unit]);
}

QString preview(const QByteArray& head, quint32 size, Database& db, const Record& record) {
	if (head.size() >= 24 && head.startsWith("\x89PNG\r\n\x1a\n")) {
		const auto* p = reinterpret_cast<const uchar*>(head.constData());
		const auto w = (quint32(p[16]) << 24) | (quint32(p[17]) << 16) | (quint32(p[18]) << 8) | quint32(p[19]);
		const auto h = (quint32(p[20]) << 24) | (quint32(p[21]) << 16) | (quint32(p[22]) << 8) | quint32(p[23]);
		if (w > 0 && h > 0) {
			return QStringLiteral("[[ binary data %1 png %2x%3 ]]").arg(sizeText(size)).arg(w).arg(h);
		}
	}
	if (!head.contains('\0')) {
		const auto truncated = head.size() < static_cast<qsizetype>(size);
		for (qsizetype cut = 0; cut <= (truncated ? 3 : 0) && cut < head.size(); ++cut) {
			auto decoder = QStringDecoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
			auto text = QString(decoder(head.first(head.size() - cut)));
			if (decoder.hasError()) continue;
			text = text.simplified();
			if (text.size() > PreviewWidth) text = text.left(PreviewWidth - 1) + QChar(0x2026);
			return text;
		}
	}
	auto tryImage = [&](QByteArray bytes) -> QString {
		QBuffer buffer(&bytes);
		buffer.open(QIODevice::ReadOnly);
		QImageReader reader(&buffer);
		const auto dimensions = reader.size();
		if (dimensions.isValid()) {
			return QStringLiteral("[[ binary data %1 %2 %3x%4 ]]")
			    .arg(sizeText(size), QString::fromLatin1(reader.format()))
			    .arg(dimensions.width())
			    .arg(dimensions.height());
		}
		return {};
	};
	if (const auto img = tryImage(head); !img.isEmpty()) return img;
	if (head.size() < static_cast<qsizetype>(size) && size > PreviewBytes) {
		if (const auto img = tryImage(db.read(record, FallbackImagePreviewBytes)); !img.isEmpty()) return img;
	}
	return QStringLiteral("[[ binary data %1 ]]").arg(sizeText(size));
}

std::optional<quint64> entryId(const QByteArray& line) {
	bool numeric = false;
	const auto id = QString::fromUtf8(line).section(u'\t', 0, 0).trimmed().toULongLong(&numeric);
	if (!numeric || id == 0) return std::nullopt;
	return id;
}

int cliphist(QStringList args) {
	while (!args.isEmpty() && args.front().startsWith(u'-') && args.front() != "--help") args.removeFirst();
	if (args.isEmpty() || args.front() == "--help") {
		std::puts("Usage: cliphist <store|list|decode|delete|delete-query|wipe|version>");
		return args.isEmpty() ? 1 : 0;
	}
	const auto command = args.takeFirst();
	if (command == "version") {
		std::puts("v0.7.0");
		return 0;
	}

	Database db;
	if (command == "store") {
		const auto state = qEnvironmentVariable("CLIPBOARD_STATE");
		const auto data = input();
		if (state == "sensitive") return 0;
		if (!db.open()) return fail("cliphist", "could not open the history database");
		if (state == "clear") return db.removeLast() ? 0 : 1;
		if (data.trimmed().isEmpty()) return 0;
		return db.add(data) ? 0 : fail("cliphist", "could not store the entry");
	}
	if (!db.open()) return fail("cliphist", "could not open the history database");

	if (command == "list") {
		QByteArray listing;
		for (auto it = db.records.rbegin(); it != db.records.rend(); ++it) {
			listing += QByteArray::number(it->id) + '\t' + preview(db.read(*it, PreviewBytes), it->size, db, *it).toUtf8() + '\n';
		}
		return output(listing) ? 0 : 1;
	}
	if (command == "decode") {
		const auto line = args.isEmpty() ? input() : args.front().toUtf8();
		const auto id = entryId(line);
		if (!id) return fail("cliphist", "input not prefixed with id");
		const auto record = db.find(*id);
		if (!record) return fail("cliphist", "id not found");
		return output(db.read(*record)) ? 0 : 1;
	}
	if (command == "delete") {
		QList<quint64> ids;
		for (const auto& line: input().split('\n')) {
			if (auto id = entryId(line)) ids.append(*id);
		}
		return db.remove(ids) ? 0 : 1;
	}
	if (command == "delete-query") {
		if (args.isEmpty()) return fail("cliphist", "expected a query");
		const auto query = args.join(u' ').toUtf8();
		QList<quint64> ids;
		for (const auto& record: db.records) {
			if (db.read(record).contains(query)) ids.append(record.id);
		}
		return db.remove(ids) ? 0 : 1;
	}
	if (command == "wipe") return db.rewrite({}) ? 0 : 1;
	return fail("cliphist", "unknown command");
}

bool sensitive(const QMimeData* mime) {
	for (const auto& format: mime->formats()) {
		if (format.contains("ExcludeClipboardContentFromMonitorProcessing")) return true;
		if (format.contains("CanIncludeInClipboardHistory")) {
			const auto value = mime->data(format);
			if (value.size() >= 4 && *reinterpret_cast<const DWORD*>(value.constData()) == 0) return true;
		}
	}
	return false;
}

QString pickType(const QMimeData* mime, const QString& wanted) {
	if (wanted.isEmpty()) {
		if (mime->hasText()) return QStringLiteral("text/plain");
		if (mime->hasImage()) return QStringLiteral("image/png");
		if (mime->hasUrls()) return QStringLiteral("text/uri-list");
		return {};
	}
	if (wanted == "text" || wanted.startsWith("text/plain") || wanted == "UTF8_STRING" || wanted == "STRING") {
		return mime->hasText() ? QStringLiteral("text/plain") : QString();
	}
	if (wanted == "image" || wanted == "image/png") {
		if (mime->hasFormat("image/png") || mime->hasImage()) return QStringLiteral("image/png");
		return {};
	}
	if (wanted.startsWith("image/") && (mime->hasFormat(wanted) || mime->hasImage())) return wanted;
	if (wanted == "text/uri-list" && mime->hasUrls()) return wanted;
	for (const auto& format: mime->formats()) {
		if (format == wanted || format.startsWith(wanted)) return format;
	}
	return {};
}

std::optional<QByteArray> contents(const QMimeData* mime, const QString& type) {
	if (type == "text/plain") return mime->text().toUtf8();
	if (type == "text/uri-list" && mime->hasUrls()) {
		QByteArray list;
		for (const auto& url: mime->urls()) list += url.toEncoded() + "\r\n";
		return list;
	}
	if (mime->hasFormat(type)) return mime->data(type);
	if (type.startsWith("image/") && mime->hasImage()) {
		QByteArray data;
		QBuffer buffer(&data);
		buffer.open(QIODevice::WriteOnly);
		if (!qvariant_cast<QImage>(mime->imageData()).save(&buffer, type.mid(6).toLatin1().constData())) return std::nullopt;
		return data;
	}
	return std::nullopt;
}

int copy(const QStringList& args) {
	QString type;
	QStringList text;
	bool parseOptions = true;
	for (qsizetype i = 0; i < args.size(); ++i) {
		const auto& argument = args[i];
		if (parseOptions && argument == "--") {
			parseOptions = false;
		} else if (parseOptions && (argument == "--help" || argument == "-h")) {
			std::puts("Usage: wl-copy [--type MIME] [TEXT] | wl-copy --clear");
			return 0;
		} else if (parseOptions && (argument == "--clear" || argument == "-c")) {
			QGuiApplication::clipboard()->clear();
			return 0;
		} else if (parseOptions && (argument == "--type" || argument == "-t")) {
			if (++i == args.size()) return fail("wl-copy", "missing MIME type");
			type = args[i];
		} else if (parseOptions && argument.startsWith("--type=")) {
			type = argument.mid(7);
		} else if (parseOptions
		           && (argument == "--foreground" || argument == "-f" || argument == "--paste-once" || argument == "-o"
		               || argument == "--trim-newline" || argument == "-n" || argument == "--primary" || argument == "-p"
		               || argument == "--regular" || argument == "--sensitive"))
		{
			continue;
		} else if (parseOptions && argument.startsWith(u'-') && argument.size() > 1) {
			return fail("wl-copy", "unknown option");
		} else {
			text.append(argument);
		}
	}
	auto data = text.isEmpty() ? input() : text.join(u' ').toUtf8();
	if (args.contains("--trim-newline") || args.contains("-n")) {
		if (data.endsWith('\n')) data.chop(1);
	}
	auto* mime = new QMimeData();
	if (type.isEmpty()) {
		type = data.startsWith("\x89PNG\r\n\x1a\n") ? QStringLiteral("image/png") : QStringLiteral("text/plain");
	}
	if (type == "text/uri-list") {
		QList<QUrl> urls;
		for (const auto& line: data.split('\n')) {
			if (line.trimmed().isEmpty() || line.startsWith('#')) continue;
			const auto url = QUrl::fromEncoded(line.trimmed());
			if (url.isValid()) urls.append(url);
		}
		mime->setUrls(urls);
	} else if (type.startsWith("text/") || type == "UTF8_STRING" || type == "STRING") {
		mime->setText(QString::fromUtf8(data));
	} else if (type.startsWith("image/")) {
		const auto image = QImage::fromData(data);
		if (image.isNull()) {
			delete mime;
			return fail("wl-copy", "could not read image data");
		}
		mime->setImageData(image.convertToFormat(image.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32));
		mime->setData(type, data);
	} else {
		mime->setData(type, data);
	}
	QGuiApplication::clipboard()->setMimeData(mime);
	OleFlushClipboard();
	return 0;
}

int paste(const QStringList& args) {
	QString type;
	bool newline = true;
	bool list = false;
	QStringList watch;
	for (qsizetype i = 0; i < args.size(); ++i) {
		const auto& argument = args[i];
		if (argument == "--type" || argument == "-t") {
			if (++i == args.size()) return fail("wl-paste", "missing MIME type");
			type = args[i];
		} else if (argument.startsWith("--type=")) {
			type = argument.mid(7);
		} else if (argument == "--no-newline" || argument == "-n") {
			newline = false;
		} else if (argument == "--list-types" || argument == "-l") {
			list = true;
		} else if (argument == "--watch" || argument == "-w") {
			watch = args.sliced(i + 1);
			if (watch.isEmpty()) return fail("wl-paste", "--watch needs a command");
			break;
		} else if (argument == "--primary" || argument == "-p") {
			continue;
		} else if (argument == "--help" || argument == "-h") {
			std::puts("Usage: wl-paste [--type MIME] [--no-newline] [--list-types] [--watch COMMAND...]");
			return 0;
		} else {
			return fail("wl-paste", "unknown option");
		}
	}

	if (!watch.isEmpty()) {
		auto run = [watch, type] {
			const auto* mime = QGuiApplication::clipboard()->mimeData();
			auto environment = QProcessEnvironment::systemEnvironment();
			QByteArray data;
			if (mime == nullptr || mime->formats().isEmpty()) {
				environment.insert("CLIPBOARD_STATE", "nil");
			} else if (sensitive(mime)) {
				environment.insert("CLIPBOARD_STATE", "sensitive");
			} else {
				const auto chosen = pickType(mime, type);
				if (chosen.isEmpty()) return;
				const auto bytes = contents(mime, chosen);
				if (!bytes) return;
				data = *bytes;
				environment.insert("CLIPBOARD_STATE", "data");
			}
			QProcess child;
			child.setProcessEnvironment(environment);
			child.setProcessChannelMode(QProcess::ForwardedChannels);
			child.start(watch.front(), watch.sliced(1));
			if (!child.waitForStarted(5000)) return;
			child.write(data);
			child.closeWriteChannel();
			child.waitForFinished(30000);
		};
		QObject::connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, run);
		run();
		return QGuiApplication::exec();
	}

	const auto* mime = QGuiApplication::clipboard()->mimeData();
	if (mime == nullptr || mime->formats().isEmpty()) return fail("wl-paste", "Nothing is copied");
	if (list) {
		auto formats = mime->formats();
		if (mime->hasText() && !formats.contains("text/plain;charset=utf-8")) formats.append("text/plain;charset=utf-8");
		if (mime->hasImage() && !formats.contains("image/png")) formats.append("image/png");
		return output((formats.join(u'\n') + u'\n').toUtf8()) ? 0 : 1;
	}
	const auto chosen = pickType(mime, type);
	if (chosen.isEmpty()) return fail("wl-paste", "No suitable type of content copied");
	auto data = contents(mime, chosen);
	if (!data) return fail("wl-paste", "could not read the clipboard");
	if (newline && chosen.startsWith("text/") && !data->endsWith('\n')) *data += '\n';
	return output(*data) ? 0 : 1;
}

}

int main(int argc, char** argv) {
	if (!qEnvironmentVariable("QT_QPA_PLATFORM").startsWith(QStringLiteral("windows"))) qunsetenv("QT_QPA_PLATFORM");
	qunsetenv("QT_QPA_PLATFORMTHEME");
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
	wchar_t path[32768] {};
	const auto length = GetModuleFileNameW(nullptr, path, sizeof(path) / sizeof(*path));
	const auto tool = QFileInfo(QString::fromWCharArray(path, length)).completeBaseName().toLower();
	if (tool == "cliphist") {
		QCoreApplication app(argc, argv);
		return cliphist(app.arguments().sliced(1));
	}
	QGuiApplication app(argc, argv);
	if (tool == "wl-copy") return copy(app.arguments().sliced(1));
	return paste(app.arguments().sliced(1));
}
