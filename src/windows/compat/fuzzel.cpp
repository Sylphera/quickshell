// Windows dmenu / launcher compatible with fuzzel (https://codeberg.org/dnkl/fuzzel).
// Reads ~/.config/fuzzel/fuzzel.ini (including nested include= files and theme
// colours), renders a frameless rounded overlay on the active monitor, and filters
// stdin entries in real time.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <qt_windows.h>

#include <qapplication.h>
#include <qclipboard.h>
#include <qcolor.h>
#include <qcursor.h>
#include <qdir.h>
#include <qelapsedtimer.h>
#include <qevent.h>
#include <qfile.h>
#include <qfileinfo.h>
#include <qfont.h>
#include <qfontdatabase.h>
#include <qfontinfo.h>
#include <qfontmetrics.h>
#include <qguiapplication.h>
#include <qimage.h>
#include <qpainter.h>
#include <qpainterpath.h>
#include <qpixmap.h>
#include <qscreen.h>
#include <qstringlist.h>
#include <qtimer.h>
#include <qwidget.h>
#include <qwindow.h>

#include "util.hpp"

using namespace Qt::StringLiterals;

namespace {

enum class MatchMode {
	Exact,
	Fzf,
	Fuzzy,
};

struct Colors {
	QColor background = QColor(0xfd, 0xf6, 0xe3, 0xdd);
	QColor text = QColor(0x65, 0x7b, 0x83, 0xff);
	QColor prompt = QColor(0x58, 0x6e, 0x75, 0xff);
	QColor placeholder = QColor(0x93, 0xa1, 0xa1, 0xff);
	QColor input = QColor(0x65, 0x7b, 0x83, 0xff);
	QColor match = QColor(0xcb, 0x4b, 0x16, 0xff);
	QColor selection = QColor(0xee, 0xe8, 0xd5, 0xdd);
	QColor selectionText = QColor(0x58, 0x6e, 0x75, 0xff);
	QColor selectionMatch = QColor(0xcb, 0x4b, 0x16, 0xff);
	QColor counter = QColor(0x93, 0xa1, 0xa1, 0xff);
	QColor border = QColor(0x00, 0x2b, 0x36, 0xff);
};

struct Config {
	QString fontSpec = u"monospace:size=12"_s;
	QString prompt = u"> "_s;
	QString placeholder;
	QString initialSearch;
	int lines = 15;
	int widthChars = 30;
	int horizontalPad = 40;
	int verticalPad = 8;
	int innerPad = 0;
	int borderWidth = 1;
	int borderRadius = 10;
	int tabs = 8;
	bool matchCounter = false;
	bool dmenu = false;
	bool dmenu0 = false;
	bool indexOutput = false;
	bool onlyMatch = false;
	bool password = false;
	QChar passwordChar = u'*';
	bool exitImmediatelyIfEmpty = false;
	MatchMode matchMode = MatchMode::Fuzzy;
	Colors colors;
};

struct Entry {
	QString raw;
	QString display;
	QString lower;
	int originalIndex = 0;
};

struct MatchResult {
	int entryIndex = 0;
	int score = 0;
};

QString expandUserPath(QString path) {
	if (path == u"~" || path.startsWith(u"~/") || path.startsWith(u"~\\")) {
		auto home = qEnvironmentVariable("HOME");
		if (home.isEmpty()) home = QDir::homePath();
		path = home + path.mid(1);
	}
	return QDir::cleanPath(path);
}

QString defaultConfigPath() {
	auto cfg = qEnvironmentVariable("XDG_CONFIG_HOME");
	if (cfg.isEmpty()) {
		auto home = qEnvironmentVariable("HOME");
		if (home.isEmpty()) home = QDir::homePath();
		cfg = home + u"/.config"_s;
	}
	return QDir::cleanPath(cfg + u"/fuzzel/fuzzel.ini"_s);
}

std::optional<QColor> parseRgbaHex(QString value) {
	value = value.trimmed();
	if (value.startsWith(u'#')) value.remove(0, 1);
	if (value.size() != 6 && value.size() != 8) return std::nullopt;
	bool ok = false;
	const auto r = value.mid(0, 2).toInt(&ok, 16);
	if (!ok) return std::nullopt;
	const auto g = value.mid(2, 2).toInt(&ok, 16);
	if (!ok) return std::nullopt;
	const auto b = value.mid(4, 2).toInt(&ok, 16);
	if (!ok) return std::nullopt;
	int a = 255;
	if (value.size() == 8) {
		a = value.mid(6, 2).toInt(&ok, 16);
		if (!ok) return std::nullopt;
	}
	return QColor(r, g, b, a);
}

bool parseBool(const QString& value, bool fallback) {
	const auto lower = value.trimmed().toLower();
	if (lower == u"yes" || lower == u"true" || lower == u"1" || lower == u"on") return true;
	if (lower == u"no" || lower == u"false" || lower == u"0" || lower == u"off") return false;
	return fallback;
}

MatchMode parseMatchMode(const QString& value, MatchMode fallback) {
	const auto lower = value.trimmed().toLower();
	if (lower == u"exact") return MatchMode::Exact;
	if (lower == u"fzf") return MatchMode::Fzf;
	if (lower == u"fuzzy") return MatchMode::Fuzzy;
	return fallback;
}

QString stripQuotesAndComment(const QString& raw) {
	const auto trimmed = raw.trimmed();
	if (trimmed.isEmpty()) return {};
	const auto quote = trimmed.front();
	if (quote == u'"' || quote == u'\'') {
		QString out;
		out.reserve(trimmed.size());
		for (qsizetype i = 1; i < trimmed.size(); ++i) {
			if (trimmed[i] == u'\\' && i + 1 < trimmed.size()) {
				const auto next = trimmed[++i];
				if (next == u'n') out += u'\n';
				else if (next == u't') out += u'\t';
				else out += next;
			} else if (trimmed[i] == quote) {
				break;
			} else {
				out += trimmed[i];
			}
		}
		return out;
	}
	const auto hash = trimmed.indexOf(u'#');
	return (hash >= 0 ? trimmed.left(hash) : trimmed).trimmed();
}

void loadIniFile(const QString& path, Config& config, int depth = 0) {
	if (depth > 8) return;
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;

	QString section = u"main"_s;
	const auto baseDir = QFileInfo(path).absolutePath();
	while (!file.atEnd()) {
		const auto line = QString::fromUtf8(file.readLine()).trimmed();
		if (line.isEmpty() || line.startsWith(u'#') || line.startsWith(u';')) continue;
		if (line.startsWith(u'[') && line.endsWith(u']')) {
			section = line.mid(1, line.size() - 2).trimmed().toLower();
			continue;
		}
		const auto eq = line.indexOf(u'=');
		if (eq <= 0) continue;
		const auto key = line.left(eq).trimmed().toLower();
		const auto val = stripQuotesAndComment(line.mid(eq + 1));

		if (key == u"include") {
			auto inc = expandUserPath(val);
			if (QFileInfo(inc).isRelative()) inc = QDir(baseDir).filePath(inc);
			loadIniFile(inc, config, depth + 1);
			continue;
		}

		if (section == u"main") {
			if (key == u"font") config.fontSpec = val;
			else if (key == u"prompt") config.prompt = val;
			else if (key == u"placeholder") config.placeholder = val;
			else if (key == u"lines") config.lines = std::clamp(val.toInt(), 1, 100);
			else if (key == u"width") config.widthChars = std::clamp(val.toInt(), 5, 300);
			else if (key == u"horizontal-pad") config.horizontalPad = std::max(0, val.toInt());
			else if (key == u"vertical-pad") config.verticalPad = std::max(0, val.toInt());
			else if (key == u"inner-pad") config.innerPad = std::max(0, val.toInt());
			else if (key == u"tabs") config.tabs = std::clamp(val.toInt(), 1, 16);
			else if (key == u"match-counter") config.matchCounter = parseBool(val, config.matchCounter);
			else if (key == u"match-mode") config.matchMode = parseMatchMode(val, config.matchMode);
		} else if (section == u"border") {
			if (key == u"width") config.borderWidth = std::clamp(val.toInt(), 0, 32);
			else if (key == u"radius") config.borderRadius = std::clamp(val.toInt(), 0, 64);
		} else if (section == u"dmenu") {
			if (key == u"exit-immediately-if-empty") {
				config.exitImmediatelyIfEmpty = parseBool(val, config.exitImmediatelyIfEmpty);
			}
		} else if (section == u"colors") {
			const auto color = parseRgbaHex(val);
			if (!color) continue;
			if (key == u"background") config.colors.background = *color;
			else if (key == u"text") config.colors.text = *color;
			else if (key == u"prompt") config.colors.prompt = *color;
			else if (key == u"placeholder") config.colors.placeholder = *color;
			else if (key == u"input") config.colors.input = *color;
			else if (key == u"match") config.colors.match = *color;
			else if (key == u"selection") config.colors.selection = *color;
			else if (key == u"selection-text") config.colors.selectionText = *color;
			else if (key == u"selection-match") config.colors.selectionMatch = *color;
			else if (key == u"counter") config.colors.counter = *color;
			else if (key == u"border") config.colors.border = *color;
		}
	}
}

QString resolveFontFamily(const QString& requested) {
	if (requested.isEmpty()) return {};
	if (requested.compare(u"monospace", Qt::CaseInsensitive) == 0) {
		return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
	}
	auto tryDirect = [](const QString& candidate) -> QString {
		const QFontInfo info{QFont(candidate)};
		if (info.family().compare(candidate, Qt::CaseInsensitive) == 0) return info.family();
		return {};
	};
	if (const auto hit = tryDirect(requested); !hit.isEmpty()) return hit;
	// Common mismatch between fontconfig ("JetBrains Mono NF") and Windows ("JetBrainsMono NF").
	const auto firstSpace = requested.indexOf(u' ');
	if (firstSpace > 0) {
		auto joined = requested;
		joined.remove(firstSpace, 1);
		if (const auto hit = tryDirect(joined); !hit.isEmpty()) return hit;
	}
	const auto families = QFontDatabase::families();
	auto compact = [](QString s) {
		s.remove(u' ');
		s.remove(u'-');
		return s.toLower();
	};
	const auto target = compact(requested);
	for (const auto& family: families) {
		if (compact(family) == target) return family;
	}
	return requested;
}

QImage blurImageFast(const QImage& source, int radius) {
	if (source.isNull() || source.width() < 4 || source.height() < 4) return {};
	// Downscale 4x then run 2 separable box-blur passes (smooth ~Gaussian look in <1 ms).
	const QSize smallSize(std::max(4, source.width() / 4), std::max(4, source.height() / 4));
	QImage img = source.scaled(smallSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
	const int w = img.width();
	const int h = img.height();
	QImage tmp(w, h, QImage::Format_ARGB32);
	const int r = std::clamp(radius, 1, 16);

	for (int pass = 0; pass < 2; ++pass) {
		// Horizontal pass
		for (int y = 0; y < h; ++y) {
			const auto* src = reinterpret_cast<const QRgb*>(img.constScanLine(y));
			auto* dst = reinterpret_cast<QRgb*>(tmp.scanLine(y));
			int sr = 0, sg = 0, sb = 0, count = 0;
			for (int x = -r; x <= r; ++x) {
				const QRgb c = src[std::clamp(x, 0, w - 1)];
				sr += qRed(c);
				sg += qGreen(c);
				sb += qBlue(c);
				++count;
			}
			for (int x = 0; x < w; ++x) {
				dst[x] = qRgba(sr / count, sg / count, sb / count, 255);
				const QRgb outC = src[std::clamp(x - r, 0, w - 1)];
				const QRgb inC = src[std::clamp(x + r + 1, 0, w - 1)];
				sr += qRed(inC) - qRed(outC);
				sg += qGreen(inC) - qGreen(outC);
				sb += qBlue(inC) - qBlue(outC);
			}
		}
		// Vertical pass
		for (int x = 0; x < w; ++x) {
			int sr = 0, sg = 0, sb = 0, count = 0;
			for (int y = -r; y <= r; ++y) {
				const QRgb c = reinterpret_cast<const QRgb*>(tmp.constScanLine(std::clamp(y, 0, h - 1)))[x];
				sr += qRed(c);
				sg += qGreen(c);
				sb += qBlue(c);
				++count;
			}
			for (int y = 0; y < h; ++y) {
				reinterpret_cast<QRgb*>(img.scanLine(y))[x] = qRgba(sr / count, sg / count, sb / count, 255);
				const QRgb outC = reinterpret_cast<const QRgb*>(tmp.constScanLine(std::clamp(y - r, 0, h - 1)))[x];
				const QRgb inC = reinterpret_cast<const QRgb*>(tmp.constScanLine(std::clamp(y + r + 1, 0, h - 1)))[x];
				sr += qRed(inC) - qRed(outC);
				sg += qGreen(inC) - qGreen(outC);
				sb += qBlue(inC) - qBlue(outC);
			}
		}
	}
	return img;
}

QFont buildFont(const QString& spec) {
	// Parse fontconfig-style specs like "JetBrains Mono NF:size=17:weight=medium"
	const auto primary = spec.section(u',', 0, 0).trimmed();
	const auto parts = primary.split(u':', Qt::SkipEmptyParts);
	QString family = parts.isEmpty() ? u"monospace"_s : parts.front().trimmed();
	double size = 12.0;
	QFont::Weight weight = QFont::Normal;
	bool italic = false;
	for (qsizetype i = 1; i < parts.size(); ++i) {
		const auto token = parts[i].trimmed();
		const auto eq = token.indexOf(u'=');
		if (eq > 0) {
			const auto k = token.left(eq).trimmed().toLower();
			const auto v = token.mid(eq + 1).trimmed().toLower();
			if (k == u"size" || k == u"pixelsize") {
				bool ok = false;
				const auto parsed = v.toDouble(&ok);
				if (ok && parsed > 4.0 && parsed < 96.0) size = parsed;
			} else if (k == u"weight") {
				if (v == u"bold") weight = QFont::Bold;
				else if (v == u"semibold" || v == u"demibold") weight = QFont::DemiBold;
				else if (v == u"medium") weight = QFont::Medium;
				else if (v == u"light") weight = QFont::Light;
				else if (v == u"thin") weight = QFont::Thin;
			} else if (k == u"slant" || k == u"style") {
				if (v.contains(u"italic") || v.contains(u"oblique")) italic = true;
				if (v.contains(u"bold")) weight = QFont::Bold;
			}
		} else {
			const auto lower = token.toLower();
			if (lower == u"bold") weight = QFont::Bold;
			else if (lower == u"italic") italic = true;
		}
	}

	QFont font;
	const auto resolved = resolveFontFamily(family);
	QStringList fallbackFamilies;
	if (!resolved.isEmpty()) fallbackFamilies << resolved;
	fallbackFamilies << u"Segoe UI Emoji"_s << u"Segoe UI Symbol"_s;
	font.setFamilies(fallbackFamilies);
	font.setPointSizeF(size);
	font.setWeight(weight);
	font.setItalic(italic);
	return font;
}

bool isBoundary(const QString& text, qsizetype index) {
	if (index <= 0) return true;
	const auto prev = text[index - 1];
	return prev.isSpace() || prev == u'_' || prev == u'-' || prev == u'/' || prev == u'.' || prev == u':' || prev == u'\t';
}

// Scores a single lowercased token against a lowercased haystack.
// Returns std::nullopt if it does not match. Optionally fills matched indices.
std::optional<int> matchToken(const QString& haystack, const QString& token, MatchMode mode,
                              std::vector<qsizetype>* positions = nullptr) {
	if (token.isEmpty()) return 0;

	// Fast path: contiguous substring match (always highest quality).
	qsizetype bestSub = -1;
	int bestSubScore = std::numeric_limits<int>::min();
	qsizetype searchFrom = 0;
	while (true) {
		const auto pos = haystack.indexOf(token, searchFrom);
		if (pos < 0) break;
		int score = 1000 + static_cast<int>(token.size()) * 20;
		if (pos == 0) score += 200;
		else if (isBoundary(haystack, pos)) score += 120;
		score -= static_cast<int>(std::min<qsizetype>(pos, 400));
		if (score > bestSubScore) {
			bestSubScore = score;
			bestSub = pos;
		}
		if (pos == 0 || isBoundary(haystack, pos)) break;
		searchFrom = pos + 1;
	}
	if (bestSub >= 0) {
		if (positions) {
			for (qsizetype i = 0; i < token.size(); ++i) positions->push_back(bestSub + i);
		}
		return bestSubScore;
	}
	if (mode == MatchMode::Exact) return std::nullopt;

	// Fast greedy subsequence match for fuzzy / fzf modes.
	qsizetype hPos = 0;
	qsizetype prevMatch = -2;
	int score = 0;
	const auto startSize = positions ? positions->size() : 0;
	for (qsizetype t = 0; t < token.size(); ++t) {
		const auto ch = token[t];
		const auto found = haystack.indexOf(ch, hPos);
		if (found < 0) {
			if (positions) positions->resize(startSize);
			return std::nullopt;
		}
		if (positions) positions->push_back(found);
		if (found == prevMatch + 1) score += 25;
		else if (found == 0) score += 40;
		else if (isBoundary(haystack, found)) score += 20;
		else score += 5;
		if (prevMatch >= 0 && found > prevMatch + 1) {
			score -= static_cast<int>(std::min<qsizetype>(found - prevMatch - 1, 20));
		}
		prevMatch = found;
		hPos = found + 1;
	}
	score -= static_cast<int>(std::min<qsizetype>(haystack.size(), 200)) / 4;
	return score;
}

std::optional<int> scoreEntry(const QString& lowerText, const QStringList& tokens, MatchMode mode,
                              std::vector<qsizetype>* positions = nullptr) {
	int total = 0;
	for (const auto& token: tokens) {
		const auto s = matchToken(lowerText, token, mode, positions);
		if (!s) {
			if (positions) positions->clear();
			return std::nullopt;
		}
		total += *s;
	}
	return total;
}

std::vector<Entry> readStdinEntries(bool nulSeparated, int tabWidth) {
	QFile in;
	if (!in.open(stdin, QIODevice::ReadOnly)) return {};
	const auto rawBytes = in.readAll();
	const char sep = nulSeparated ? '\0' : '\n';
	const auto parts = rawBytes.split(sep);

	std::vector<Entry> entries;
	entries.reserve(static_cast<size_t>(parts.size()));
	const auto tabSpaces = QString(std::clamp(tabWidth, 1, 8), u' ');
	int idx = 0;
	for (const auto& chunk: parts) {
		auto bytes = chunk;
		if (!nulSeparated && bytes.endsWith('\r')) bytes.chop(1);
		if (bytes.isEmpty()) continue;
		const auto raw = QString::fromUtf8(bytes);
		// Strip optional dmenu/rofi metadata after NUL (\0icon\x1f...)
		const auto nulPos = raw.indexOf(QChar(0));
		auto display = nulPos >= 0 ? raw.left(nulPos) : raw;
		display.replace(u'\t', tabSpaces);
		Entry entry;
		entry.raw = raw;
		entry.display = std::move(display);
		entry.lower = entry.display.toLower();
		entry.originalIndex = idx++;
		entries.push_back(std::move(entry));
	}
	return entries;
}

class FuzzelWindow final: public QWidget {
public:
	FuzzelWindow(const Config& cfg, std::vector<Entry> items, HWND previousFg)
	    : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool)
	    , config(cfg)
	    , entries(std::move(items))
	    , previousForeground(previousFg)
	    , uiFont(buildFont(cfg.fontSpec)) {
		this->setAttribute(Qt::WA_TranslucentBackground);
		this->setAttribute(Qt::WA_NoSystemBackground);
		this->setFocusPolicy(Qt::StrongFocus);
		this->setMouseTracking(true);
		this->setFont(this->uiFont);

		this->query = this->config.initialSearch;
		this->cursorPos = this->query.size();
		this->refilter();

		auto* screen = QGuiApplication::screenAt(QCursor::pos());
		if (!screen) screen = QGuiApplication::primaryScreen();
		this->winId();
		if (screen && this->windowHandle()) this->windowHandle()->setScreen(screen);

		this->computeGeometry(screen);
		if (screen && this->config.colors.background.alpha() < 255) {
			const auto local = this->geometry().topLeft() - screen->geometry().topLeft();
			const auto shot = screen->grabWindow(0, local.x(), local.y(), this->width(), this->height());
			if (!shot.isNull()) this->blurredBackdrop = blurImageFast(shot.toImage(), 4);
		}

		this->caretTimer.setInterval(530);
		QObject::connect(&this->caretTimer, &QTimer::timeout, this, [this] {
			this->caretVisible = !this->caretVisible;
			this->update();
		});
		this->caretTimer.start();

		this->animTimer.setInterval(8);
		QObject::connect(&this->animTimer, &QTimer::timeout, this, [this] {
			if (this->aliveTimer.elapsed() >= OpenAnimMs) this->animTimer.stop();
			this->update();
		});
		this->aliveTimer.start();
		this->animTimer.start();
		this->lastGlobalMousePos = QCursor::pos();
	}

	std::optional<QString> chosenOutput() const { return this->output; }

	void activateOverlay() {
		this->show();
		this->raise();
		auto* hwnd = reinterpret_cast<HWND>(this->winId());
		qs::windows::forceForegroundWindow(hwnd);
		this->activateWindow();
		this->setFocus(Qt::ActiveWindowFocusReason);
	}

protected:
	void paintEvent(QPaintEvent*) override {
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		p.setRenderHint(QPainter::TextAntialiasing, true);
		p.setRenderHint(QPainter::SmoothPixmapTransform, true);
		p.setFont(this->uiFont);

		const qint64 elapsed = this->aliveTimer.elapsed();
		if (elapsed < OpenAnimMs) {
			const qreal t = std::clamp(static_cast<qreal>(elapsed) / static_cast<qreal>(OpenAnimMs), 0.0, 1.0);
			const qreal eased = 1.0 - std::pow(1.0 - t, 3.0);
			const qreal scale = 0.80 + 0.20 * eased;
			p.setOpacity(eased);
			const QPointF center(this->width() * 0.5, this->height() * 0.5);
			p.translate(center);
			p.scale(scale, scale);
			p.translate(-center);
		}

		const QFontMetrics fm(this->uiFont);
		const qreal bw = this->config.borderWidth;
		const qreal radius = this->config.borderRadius;
		const QRectF outer = QRectF(this->rect()).adjusted(bw * 0.5, bw * 0.5, -bw * 0.5, -bw * 0.5);

		QPainterPath bgPath;
		bgPath.addRoundedRect(outer, radius, radius);
		if (!this->blurredBackdrop.isNull()) {
			p.save();
			p.setClipPath(bgPath);
			p.drawImage(outer, this->blurredBackdrop);
			p.restore();
		}
		p.fillPath(bgPath, this->config.colors.background);
		if (bw > 0) {
			p.setPen(QPen(this->config.colors.border, bw));
			p.drawPath(bgPath);
		}

		const int left = this->config.borderWidth + this->config.horizontalPad;
		const int right = this->width() - this->config.borderWidth - this->config.horizontalPad;
		const int contentWidth = std::max(40, right - left);
		int y = this->config.borderWidth + this->config.verticalPad;

		// Prompt + input + counter row
		const int promptHeight = this->rowHeight;
		const int baselineOffset = (promptHeight + fm.ascent() - fm.descent()) / 2;

		int counterWidth = 0;
		QString counterText;
		if (this->config.matchCounter) {
			counterText = QStringLiteral("%1/%2").arg(this->matches.size()).arg(this->entries.size());
			counterWidth = fm.horizontalAdvance(counterText) + 12;
			p.setPen(this->config.colors.counter);
			p.drawText(QRect(right - counterWidth, y, counterWidth, promptHeight),
			           Qt::AlignRight | Qt::AlignVCenter, counterText);
		}

		int x = left;
		if (!this->config.prompt.isEmpty()) {
			p.setPen(this->config.colors.prompt);
			p.drawText(x, y + baselineOffset, this->config.prompt);
			x += fm.horizontalAdvance(this->config.prompt);
		}

		const int inputMaxW = std::max(20, (right - counterWidth) - x);
		p.save();
		p.setClipRect(QRect(x - 1, y, inputMaxW + 2, promptHeight));
		if (this->query.isEmpty()) {
			if (!this->config.placeholder.isEmpty()) {
				p.setPen(this->config.colors.placeholder);
				p.drawText(x, y + baselineOffset, this->config.placeholder);
			}
			if (this->caretVisible) {
				p.fillRect(QRect(x, y + 3, 2, promptHeight - 6), this->config.colors.input);
			}
		} else {
			const auto shown = this->config.password
			                       ? QString(this->query.size(), this->config.passwordChar)
			                       : this->query;
			const int caretX = fm.horizontalAdvance(shown.left(this->cursorPos));
			int scrollX = 0;
			if (caretX > inputMaxW - 4) scrollX = caretX - (inputMaxW - 4);
			p.setPen(this->config.colors.input);
			p.drawText(x - scrollX, y + baselineOffset, shown);
			if (this->caretVisible) {
				p.fillRect(QRect(x - scrollX + caretX, y + 3, 2, promptHeight - 6), this->config.colors.input);
			}
		}
		p.restore();

		y += promptHeight + this->config.innerPad;

		// Visible result rows
		const int visibleCount = std::min(this->visibleLines, static_cast<int>(this->matches.size()) - this->scrollOffset);
		const auto tokens = this->queryTokens();
		const qreal selRadius = std::min<qreal>(radius * 0.5, 6.0);
		const int padX = 8;

		for (int row = 0; row < visibleCount; ++row) {
			const int matchIdx = this->scrollOffset + row;
			const auto& entry = this->entries[static_cast<size_t>(this->matches[static_cast<size_t>(matchIdx)].entryIndex)];
			const bool isSelected = (matchIdx == this->selected);
			const QRect rowRect(left - padX, y + row * this->rowHeight, contentWidth + padX * 2, this->rowHeight);

			if (isSelected) {
				QPainterPath selPath;
				selPath.addRoundedRect(QRectF(rowRect), selRadius, selRadius);
				p.fillPath(selPath, this->config.colors.selection);
			}

			const QColor baseColor = isSelected ? this->config.colors.selectionText : this->config.colors.text;
			const QColor matchColor = isSelected ? this->config.colors.selectionMatch : this->config.colors.match;

			this->drawHighlightedText(p, fm, entry, tokens, left, y + row * this->rowHeight + baselineOffset,
			                          contentWidth, baseColor, matchColor);
		}

		// Thin scroll indicator when list overflows
		if (static_cast<int>(this->matches.size()) > this->visibleLines && this->visibleLines > 0) {
			const int listTop = y;
			const int listHeight = this->visibleLines * this->rowHeight;
			const qreal ratio = static_cast<qreal>(this->visibleLines) / static_cast<qreal>(this->matches.size());
			const int thumbH = std::max(18, static_cast<int>(listHeight * ratio));
			const int maxScroll = static_cast<int>(this->matches.size()) - this->visibleLines;
			const int thumbY = listTop + (maxScroll > 0 ? (listHeight - thumbH) * this->scrollOffset / maxScroll : 0);
			QColor barColor = this->config.colors.counter;
			barColor.setAlpha(std::min(barColor.alpha(), 140));
			p.setPen(Qt::NoPen);
			p.setBrush(barColor);
			p.drawRoundedRect(QRect(this->width() - this->config.borderWidth - 8, thumbY, 3, thumbH), 1.5, 1.5);
		}
	}

	void keyPressEvent(QKeyEvent* event) override {
		const auto key = event->key();
		const auto mods = event->modifiers();
		const bool ctrl = (mods & Qt::ControlModifier) != 0;
		const bool shift = (mods & Qt::ShiftModifier) != 0;

		this->caretVisible = true;
		this->caretTimer.start();

		if (key == Qt::Key_Escape || (ctrl && (key == Qt::Key_C || key == Qt::Key_G))) {
			this->cancel();
			return;
		}
		if (key == Qt::Key_Return || key == Qt::Key_Enter) {
			this->accept(shift || ctrl);
			return;
		}
		if (key == Qt::Key_Down || (ctrl && (key == Qt::Key_N || key == Qt::Key_J)) || (key == Qt::Key_Tab && !shift)) {
			this->moveSelection(1, true);
			return;
		}
		if (key == Qt::Key_Up || (ctrl && (key == Qt::Key_P || key == Qt::Key_K)) || key == Qt::Key_Backtab
		    || (key == Qt::Key_Tab && shift))
		{
			this->moveSelection(-1, true);
			return;
		}
		if (key == Qt::Key_PageDown) {
			this->moveSelection(this->visibleLines, false);
			return;
		}
		if (key == Qt::Key_PageUp) {
			this->moveSelection(-this->visibleLines, false);
			return;
		}
		if (key == Qt::Key_Left && !ctrl) {
			if (this->cursorPos > 0) --this->cursorPos;
			this->update();
			return;
		}
		if (key == Qt::Key_Right && !ctrl) {
			if (this->cursorPos < this->query.size()) ++this->cursorPos;
			this->update();
			return;
		}
		if (key == Qt::Key_Home || (ctrl && key == Qt::Key_A)) {
			this->cursorPos = 0;
			this->update();
			return;
		}
		if (key == Qt::Key_End || (ctrl && key == Qt::Key_E)) {
			this->cursorPos = this->query.size();
			this->update();
			return;
		}
		if (ctrl && key == Qt::Key_U) {
			this->query.remove(0, this->cursorPos);
			this->cursorPos = 0;
			this->refilter();
			return;
		}
		if (ctrl && key == Qt::Key_W) {
			this->deletePrevWord();
			return;
		}
		if (ctrl && key == Qt::Key_V) {
			if (const auto* clip = QGuiApplication::clipboard()) {
				auto pasted = clip->text();
				pasted.replace(u'\r', u' ');
				pasted.replace(u'\n', u' ');
				if (!pasted.isEmpty()) {
					this->query.insert(this->cursorPos, pasted);
					this->cursorPos += pasted.size();
					this->refilter();
				}
			}
			return;
		}
		if (key == Qt::Key_Backspace) {
			if (ctrl) {
				this->deletePrevWord();
			} else if (this->cursorPos > 0) {
				this->query.remove(this->cursorPos - 1, 1);
				--this->cursorPos;
				this->refilter();
			}
			return;
		}
		if (key == Qt::Key_Delete) {
			if (this->cursorPos < this->query.size()) {
				this->query.remove(this->cursorPos, 1);
				this->refilter();
			}
			return;
		}

		const auto text = event->text();
		if (!ctrl && !text.isEmpty() && text[0].isPrint()) {
			this->query.insert(this->cursorPos, text);
			this->cursorPos += text.size();
			this->refilter();
			return;
		}
		QWidget::keyPressEvent(event);
	}

	void wheelEvent(QWheelEvent* event) override {
		const auto delta = event->angleDelta().y();
		if (delta > 0) this->moveSelection(-1, false);
		else if (delta < 0) this->moveSelection(1, false);
		event->accept();
	}

	void mouseMoveEvent(QMouseEvent* event) override {
		const auto globalPos = event->globalPosition().toPoint();
		if (globalPos == this->lastGlobalMousePos) return;
		this->lastGlobalMousePos = globalPos;
		const int idx = this->hitTestRow(event->position().toPoint());
		if (idx >= 0 && idx != this->selected) {
			this->selected = idx;
			this->update();
		}
	}

	void mousePressEvent(QMouseEvent* event) override {
		if (event->button() == Qt::RightButton) {
			this->cancel();
			return;
		}
		if (event->button() == Qt::LeftButton) {
			const int idx = this->hitTestRow(event->position().toPoint());
			if (idx >= 0) {
				this->selected = idx;
				this->accept(false);
			}
		}
	}

	bool event(QEvent* event) override {
		if (event->type() == QEvent::WindowDeactivate && this->aliveTimer.elapsed() > 180) {
			this->cancel();
			return true;
		}
		return QWidget::event(event);
	}

	void closeEvent(QCloseEvent* event) override {
		if (!this->finished) this->restorePreviousFocus();
		QWidget::closeEvent(event);
	}

private:
	void computeGeometry(QScreen* screen) {
		const QFontMetrics fm(this->uiFont);
		this->rowHeight = std::max(fm.height() + 8, 26);
		this->visibleLines = this->config.lines;
		if (this->entries.empty()) this->visibleLines = 0;
		else this->visibleLines = std::min(this->config.lines, static_cast<int>(this->entries.size()));

		const int charW = std::max(fm.horizontalAdvance(u'0'), fm.averageCharWidth());
		int w = charW * this->config.widthChars + this->config.horizontalPad * 2 + this->config.borderWidth * 2;
		int h = this->config.borderWidth * 2 + this->config.verticalPad * 2 + this->rowHeight
		        + (this->visibleLines > 0 ? this->config.innerPad + this->visibleLines * this->rowHeight : 0);

		const QRect bounds = screen ? screen->availableGeometry() : QRect(0, 0, 1920, 1080);
		w = std::clamp(w, 320, static_cast<int>(bounds.width() * 0.85));
		const int maxH = static_cast<int>(bounds.height() * 0.85);
		if (h > maxH && this->visibleLines > 1) {
			const int chrome = this->config.borderWidth * 2 + this->config.verticalPad * 2 + this->rowHeight + this->config.innerPad;
			this->visibleLines = std::max(1, (maxH - chrome) / this->rowHeight);
			h = chrome + this->visibleLines * this->rowHeight;
		}

		const int x = bounds.x() + (bounds.width() - w) / 2;
		const int y = bounds.y() + (bounds.height() - h) / 2;
		this->setGeometry(x, y, w, h);
	}

	int hitTestRow(const QPoint& pos) const {
		const int listTop = this->config.borderWidth + this->config.verticalPad + this->rowHeight + this->config.innerPad;
		if (pos.y() < listTop) return -1;
		const int row = (pos.y() - listTop) / this->rowHeight;
		if (row < 0 || row >= this->visibleLines) return -1;
		const int idx = this->scrollOffset + row;
		if (idx < 0 || idx >= static_cast<int>(this->matches.size())) return -1;
		return idx;
	}

	QStringList queryTokens() const {
		return this->query.toLower().split(u' ', Qt::SkipEmptyParts);
	}

	void refilter() {
		this->matches.clear();
		const auto tokens = this->queryTokens();
		if (tokens.isEmpty()) {
			this->matches.reserve(this->entries.size());
			for (int i = 0; i < static_cast<int>(this->entries.size()); ++i) {
				this->matches.push_back({.entryIndex = i, .score = 0});
			}
		} else {
			for (int i = 0; i < static_cast<int>(this->entries.size()); ++i) {
				if (const auto score = scoreEntry(this->entries[static_cast<size_t>(i)].lower, tokens, this->config.matchMode)) {
					this->matches.push_back({.entryIndex = i, .score = *score});
				}
			}
			std::stable_sort(this->matches.begin(), this->matches.end(), [](const MatchResult& a, const MatchResult& b) {
				return a.score > b.score;
			});
		}
		this->selected = 0;
		this->scrollOffset = 0;
		this->update();
	}

	void moveSelection(int delta, bool wrap) {
		const int count = static_cast<int>(this->matches.size());
		if (count <= 0) return;
		int next = this->selected + delta;
		if (wrap) {
			next = ((next % count) + count) % count;
		} else {
			next = std::clamp(next, 0, count - 1);
		}
		this->selected = next;
		if (this->visibleLines > 0) {
			if (this->selected < this->scrollOffset) this->scrollOffset = this->selected;
			else if (this->selected >= this->scrollOffset + this->visibleLines) {
				this->scrollOffset = this->selected - this->visibleLines + 1;
			}
		}
		this->update();
	}

	void deletePrevWord() {
		if (this->cursorPos <= 0) return;
		qsizetype pos = this->cursorPos;
		while (pos > 0 && this->query[pos - 1].isSpace()) --pos;
		while (pos > 0 && !this->query[pos - 1].isSpace()) --pos;
		this->query.remove(pos, this->cursorPos - pos);
		this->cursorPos = pos;
		this->refilter();
	}

	void drawHighlightedText(QPainter& p, const QFontMetrics& fm, const Entry& entry, const QStringList& tokens,
	                         int x, int baselineY, int maxWidth, const QColor& baseColor, const QColor& matchColor) const {
		const auto elided = fm.elidedText(entry.display, Qt::ElideRight, maxWidth);
		if (tokens.isEmpty()) {
			p.setPen(baseColor);
			p.drawText(x, baselineY, elided);
			return;
		}

		std::vector<qsizetype> hitPositions;
		scoreEntry(entry.lower, tokens, this->config.matchMode, &hitPositions);
		if (hitPositions.empty()) {
			p.setPen(baseColor);
			p.drawText(x, baselineY, elided);
			return;
		}

		std::vector<bool> mask(static_cast<size_t>(elided.size()), false);
		const qsizetype limit = (elided.size() < entry.display.size()) ? std::max<qsizetype>(0, elided.size() - 1) : elided.size();
		for (const auto pos: hitPositions) {
			if (pos >= 0 && pos < limit) mask[static_cast<size_t>(pos)] = true;
		}

		// Paint contiguous runs of highlighted / non-highlighted characters.
		int curX = x;
		qsizetype i = 0;
		while (i < elided.size()) {
			const bool hi = mask[static_cast<size_t>(i)];
			qsizetype j = i + 1;
			while (j < elided.size() && mask[static_cast<size_t>(j)] == hi) ++j;
			if (j < elided.size() && elided[j - 1].isHighSurrogate() && elided[j].isLowSurrogate()) ++j;
			const auto segment = elided.mid(i, j - i);
			p.setPen(hi ? matchColor : baseColor);
			p.drawText(curX, baselineY, segment);
			curX += fm.horizontalAdvance(segment);
			i = j;
		}
	}

	void restorePreviousFocus() {
		if (this->previousForeground && IsWindow(this->previousForeground) && IsWindowVisible(this->previousForeground)) {
			auto* self = reinterpret_cast<HWND>(this->winId());
			if (GetForegroundWindow() == self) SetForegroundWindow(this->previousForeground);
		}
	}

	void accept(bool useRawInput) {
		if (this->finished) return;
		if (!useRawInput && !this->matches.empty() && this->selected >= 0
		    && this->selected < static_cast<int>(this->matches.size()))
		{
			const auto& entry = this->entries[static_cast<size_t>(this->matches[static_cast<size_t>(this->selected)].entryIndex)];
			this->output = this->config.indexOutput ? QString::number(entry.originalIndex) : entry.raw;
		} else if (!this->config.onlyMatch) {
			this->output = this->query;
		} else {
			return;
		}
		this->finished = true;
		this->hide();
		this->restorePreviousFocus();
		QCoreApplication::exit(0);
	}

	void cancel() {
		if (this->finished) return;
		this->finished = true;
		this->hide();
		this->restorePreviousFocus();
		QCoreApplication::exit(1);
	}

	Config config;
	std::vector<Entry> entries;
	std::vector<MatchResult> matches;
	HWND previousForeground = nullptr;
	QFont uiFont;
	QString query;
	qsizetype cursorPos = 0;
	int selected = 0;
	int scrollOffset = 0;
	int rowHeight = 28;
	int visibleLines = 15;
	bool caretVisible = true;
	bool finished = false;
	QPoint lastGlobalMousePos;
	std::optional<QString> output;
	static constexpr qint64 OpenAnimMs = 150;
	QImage blurredBackdrop;
	QTimer caretTimer;
	QTimer animTimer;
	QElapsedTimer aliveTimer;
};

void printHelp() {
	std::puts("Usage: fuzzel [OPTION]...\n"
	          "  -d, --dmenu                    dmenu mode (read entries from stdin)\n"
	          "      --dmenu0                   NUL-separated dmenu mode\n"
	          "  -C, --config=PATH              path to fuzzel.ini\n"
	          "  -p, --prompt=STRING            prompt text\n"
	          "      --placeholder=STRING       placeholder text\n"
	          "      --search=STRING            initial search text\n"
	          "  -l, --lines=N                  number of visible lines\n"
	          "  -w, --width=N                  window width in characters\n"
	          "      --match-mode=exact|fzf|fuzzy\n"
	          "      --index                    print 0-based index of chosen item\n"
	          "      --only-match               require selecting an existing entry\n"
	          "      --counter / --no-counter   show match counter\n"
	          "      --exit-immediately-if-empty\n"
	          "  -h, --help                     show this help\n"
	          "  -v, --version                  show version");
}

} // namespace

int main(int argc, char** argv) {
	if (!qEnvironmentVariable("QT_QPA_PLATFORM").startsWith(u"windows"_s)) qunsetenv("QT_QPA_PLATFORM");
	qunsetenv("QT_QPA_PLATFORMTHEME");
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);

	QApplication app(argc, argv);
	const auto args = app.arguments().sliced(1);

	// First pass: check help/version and custom --config path.
	QString configPath = defaultConfigPath();
	for (qsizetype i = 0; i < args.size(); ++i) {
		const auto& arg = args[i];
		if (arg == u"-h" || arg == u"--help") {
			printHelp();
			return 0;
		}
		if (arg == u"-v" || arg == u"--version") {
			std::puts("fuzzel 1.11.1 (Riceport port)");
			return 0;
		}
		if ((arg == u"-C" || arg == u"--config") && i + 1 < args.size()) {
			configPath = expandUserPath(args[++i]);
		} else if (arg.startsWith(u"--config=")) {
			configPath = expandUserPath(arg.mid(9));
		}
	}

	Config config;
	loadIniFile(configPath, config);

	// Second pass: CLI arguments override fuzzel.ini.
	auto takeValue = [&](qsizetype& i, const QString& prefix) -> std::optional<QString> {
		if (args[i].startsWith(prefix + u'=')) return args[i].mid(prefix.size() + 1);
		if (args[i] == prefix && i + 1 < args.size()) return args[++i];
		return std::nullopt;
	};

	for (qsizetype i = 0; i < args.size(); ++i) {
		const auto& arg = args[i];
		std::optional<QString> v;
		if (arg == u"-d" || arg == u"--dmenu") config.dmenu = true;
		else if (arg == u"--dmenu0") {
			config.dmenu = true;
			config.dmenu0 = true;
		} else if (arg == u"--index") config.indexOutput = true;
		else if (arg == u"--only-match") config.onlyMatch = true;
		else if (arg == u"--counter" || arg == u"--match-counter") config.matchCounter = true;
		else if (arg == u"--no-counter") config.matchCounter = false;
		else if (arg == u"--exit-immediately-if-empty") config.exitImmediatelyIfEmpty = true;
		else if (arg == u"--password") config.password = true;
		else if (arg.startsWith(u"--password=")) {
			config.password = true;
			const auto ch = arg.mid(11);
			if (!ch.isEmpty()) config.passwordChar = ch[0];
		} else if ((v = takeValue(i, u"--prompt"_s))) config.prompt = *v;
		else if ((v = takeValue(i, u"-p"_s))) config.prompt = *v;
		else if ((v = takeValue(i, u"--placeholder"_s))) config.placeholder = *v;
		else if ((v = takeValue(i, u"--search"_s))) config.initialSearch = *v;
		else if ((v = takeValue(i, u"--lines"_s))) config.lines = std::clamp(v->toInt(), 1, 100);
		else if ((v = takeValue(i, u"-l"_s))) config.lines = std::clamp(v->toInt(), 1, 100);
		else if ((v = takeValue(i, u"--width"_s))) config.widthChars = std::clamp(v->toInt(), 5, 300);
		else if ((v = takeValue(i, u"-w"_s))) config.widthChars = std::clamp(v->toInt(), 5, 300);
		else if ((v = takeValue(i, u"--font"_s))) config.fontSpec = *v;
		else if ((v = takeValue(i, u"-f"_s))) config.fontSpec = *v;
		else if ((v = takeValue(i, u"--match-mode"_s))) config.matchMode = parseMatchMode(*v, config.matchMode);
		else if ((v = takeValue(i, u"--horizontal-pad"_s))) config.horizontalPad = std::max(0, v->toInt());
		else if ((v = takeValue(i, u"-P"_s))) config.horizontalPad = std::max(0, v->toInt());
		else if ((v = takeValue(i, u"--vertical-pad"_s))) config.verticalPad = std::max(0, v->toInt());
		else if ((v = takeValue(i, u"-y"_s))) config.verticalPad = std::max(0, v->toInt());
		else if ((v = takeValue(i, u"--inner-pad"_s))) config.innerPad = std::max(0, v->toInt());
		else if ((v = takeValue(i, u"--border-width"_s))) config.borderWidth = std::clamp(v->toInt(), 0, 32);
		else if ((v = takeValue(i, u"-B"_s))) config.borderWidth = std::clamp(v->toInt(), 0, 32);
		else if ((v = takeValue(i, u"--border-radius"_s))) config.borderRadius = std::clamp(v->toInt(), 0, 64);
		else if ((v = takeValue(i, u"-r"_s))) config.borderRadius = std::clamp(v->toInt(), 0, 64);
		else if ((v = takeValue(i, u"--background-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.background = *c;
		} else if ((v = takeValue(i, u"-b"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.background = *c;
		} else if ((v = takeValue(i, u"--text-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.text = *c;
		} else if ((v = takeValue(i, u"-t"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.text = *c;
		} else if ((v = takeValue(i, u"--match-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.match = *c;
		} else if ((v = takeValue(i, u"-m"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.match = *c;
		} else if ((v = takeValue(i, u"--selection-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.selection = *c;
		} else if ((v = takeValue(i, u"-s"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.selection = *c;
		} else if ((v = takeValue(i, u"--selection-text-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.selectionText = *c;
		} else if ((v = takeValue(i, u"-S"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.selectionText = *c;
		} else if ((v = takeValue(i, u"--selection-match-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.selectionMatch = *c;
		} else if ((v = takeValue(i, u"-M"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.selectionMatch = *c;
		} else if ((v = takeValue(i, u"--border-color"_s))) {
			if (auto c = parseRgbaHex(*v)) config.colors.border = *c;
		} else if ((v = takeValue(i, u"--config"_s))) {
			// Already handled in first pass.
		} else if ((v = takeValue(i, u"-C"_s))) {
			// Already handled in first pass.
		} else if (arg == u"--tabs" || arg == u"--layer" || arg == u"--anchor" || arg == u"--icon-theme"
		           || arg == u"--dpi-aware" || arg == u"--output" || arg == u"-o")
		{
			if (i + 1 < args.size()) ++i;
		}
	}

	std::vector<Entry> entries;
	if (config.dmenu || !_isatty(_fileno(stdin))) {
		entries = readStdinEntries(config.dmenu0, config.tabs);
	}
	if (config.exitImmediatelyIfEmpty && entries.empty()) return 1;

	HWND previousFg = GetForegroundWindow();
	FuzzelWindow window(config, std::move(entries), previousFg);
	window.activateOverlay();

	const int code = app.exec();
	if (code == 0 && window.chosenOutput()) {
		auto out = window.chosenOutput()->toUtf8();
		out.append(config.dmenu0 ? '\0' : '\n');
		std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
		std::fflush(stdout);
	}
	return code;
}
