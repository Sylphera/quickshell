#include "wm_mirror.hpp"

#include <algorithm>
#include <utility>

#include <qcborarray.h>
#include <qcbormap.h>
#include <qcborvalue.h>
#include <qguiapplication.h>
#include <qobject.h>
#include <qproperty.h>
#include <qrect.h>
#include <qscreen.h>
#include <qstring.h>

#include "state_channel.hpp"
#include "shell_bridge.hpp"
#include "output_names.hpp"

namespace qs::windows {

namespace {

QRect rectFrom(const QCborValue& value) {
	auto array = value.toArray();
	if (array.size() != 4) return {};
	return {
	    static_cast<int>(array.at(0).toInteger()),
	    static_cast<int>(array.at(1).toInteger()),
	    static_cast<int>(array.at(2).toInteger()),
	    static_cast<int>(array.at(3).toInteger()),
	};
}

QScreen* screenNamed(const QString& name) {
	if (name.isEmpty()) return nullptr;
	return riceport::outputs::screenNamed(name);
}

HWND hwndFrom(const QCborValue& value) {
	return reinterpret_cast<HWND>(static_cast<quintptr>(value.toInteger())); // NOLINT
}

} // namespace

MirrorWindow::MirrorWindow(WmMirror* mirror, HWND hwnd): QObject(mirror), mirror(mirror), mHwnd(hwnd) {}

quint64 MirrorWindow::address() const {
	return static_cast<quint64>(reinterpret_cast<quintptr>(this->mHwnd));
}

QString MirrorWindow::addressHex() const { return QString::number(this->address(), 16); }

MirrorWindow* MirrorWindow::owner() const {
	auto* owner = GetWindow(this->mHwnd, GW_OWNER);
	return owner == nullptr ? nullptr : this->mirror->windowFor(owner);
}

void MirrorWindow::apply(const QCborMap& fields) {
	auto has = [&fields](const char* key) { return fields.contains(QString::fromLatin1(key)); };
	auto get = [&fields](const char* key) { return fields.value(QString::fromLatin1(key)); };

	if (has("tiled")) this->mTiled = static_cast<qint32>(get("tiled").toInteger());
	if (has("ov")) this->mOverview = rectFrom(get("ov"));
	if (has("special")) this->mSpecial = get("special").toBool();

	if (has("title")) this->bTitle = get("title").toString();
	if (has("app")) this->bAppId = get("app").toString();
	if (has("exe")) this->bExePath = get("exe").toString();
	if (has("pid")) this->bPid = static_cast<quint32>(get("pid").toInteger());
	if (has("screen")) this->bScreen = screenNamed(get("screen").toString());
	if (has("rect")) this->bRect = rectFrom(get("rect"));
	if (has("min")) this->bMinimized = get("min").toBool();
	if (has("max")) this->bMaximized = get("max").toBool();
	if (has("fs")) this->bFullscreen = get("fs").toBool();
	if (has("act")) this->bActivated = get("act").toBool();
	if (has("desk")) this->bDesktop = static_cast<qint32>(get("desk").toInteger());
}

void MirrorWindow::command(const QString& op, const QCborValue& value) {
	this->mirror->send({
	    {QStringLiteral("t"), QStringLiteral("win")},
	    {QStringLiteral("w"), static_cast<qint64>(this->address())},
	    {QStringLiteral("op"), op},
	    {QStringLiteral("v"), value},
	});
}

void MirrorWindow::activate(bool followDesktop) { this->command(QStringLiteral("activate"), followDesktop); }
void MirrorWindow::close() { this->command(QStringLiteral("close")); }
void MirrorWindow::setMinimized(bool minimized) { this->command(QStringLiteral("minimize"), minimized); }
void MirrorWindow::setMaximized(bool maximized) { this->command(QStringLiteral("maximize"), maximized); }
void MirrorWindow::setFullscreen(bool fullscreen) { this->command(QStringLiteral("fullscreen"), fullscreen); }

void MirrorWindow::fullscreenOn(QScreen* screen) {
	this->command(QStringLiteral("fullscreenOn"), screen == nullptr ? QString() : screen->name());
}

WmMirror* WmMirror::instance() {
	static auto* mirror = new WmMirror(); // NOLINT
	return mirror;
}

WmMirror::WmMirror() {
	this->channel = new riceport::state::Client(
	    riceport::state::pipeName(),
	    [this](const QCborMap& message) { this->apply(message); },
	    this
	);
	QObject::connect(this->channel, &riceport::state::Client::connected, this, &WmMirror::reconnected);
}

void WmMirror::send(const QCborMap& command) {
	this->remember(command);
	this->channel->send(command);
}

QByteArray WmMirror::hyprQuery(const QCborMap& request) {
	return this->channel->query(request);
}

bool WmMirror::isWindowOnCurrentDesktop(HWND hwnd) {
	return this->hyprQuery({{QStringLiteral("t"), QStringLiteral("deskOnCurrent")}, {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(hwnd))}}) == "1";
}

bool WmMirror::isWindowPinned(HWND hwnd) {
	return this->hyprQuery({{QStringLiteral("t"), QStringLiteral("deskPinned")}, {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(hwnd))}}) == "1";
}

bool WmMirror::pinWindow(HWND hwnd, bool pinned) {
	return this->hyprQuery({
	           {QStringLiteral("t"), QStringLiteral("deskPin")},
	           {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(hwnd))},
	           {QStringLiteral("v"), pinned},
	       })
	    == "1";
}

void WmMirror::moveWindowToDesktop(HWND hwnd, qsizetype index) {
	this->send({
	    {QStringLiteral("t"), QStringLiteral("deskMove")},
	    {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(hwnd))},
	    {QStringLiteral("i"), index},
	});
}

void WmMirror::loadHyprlandConfig() {
	this->mHyprConfigRequested = true;
	this->send({{QStringLiteral("t"), QStringLiteral("hyprConfig")}});
}

void WmMirror::invokeLua(int function) {
	this->send({{QStringLiteral("t"), QStringLiteral("luaInvoke")}, {QStringLiteral("fn"), function}});
}

void WmMirror::remember(const QCborMap& command) {
	const auto type = command.value(QStringLiteral("t")).toString();
	const auto panelKey = [&command]() {
		return QStringLiteral("panel:") + QString::number(command.value(QStringLiteral("id")).toInteger());
	};
	QString key;
	auto stored = command;
	if (type == QStringLiteral("watchSettings")) {
		key = QStringLiteral("watch:") + command.value(QStringLiteral("g")).toString();
	} else if (type == QStringLiteral("panelAdd")) {
		key = panelKey();
	} else if (type == QStringLiteral("panelStack")) {
		key = panelKey();
		if (this->standing.value(key).value(QStringLiteral("t")).toString() == QStringLiteral("panelAdd")) {
			stored.insert(QStringLiteral("t"), QStringLiteral("panelAdd"));
		}
	} else if (type == QStringLiteral("panelRemove")) {
		key = panelKey();
		auto found = this->standing.find(key);
		if (found == this->standing.end()) return;
		found->insert(QStringLiteral("t"), QStringLiteral("panelStack"));
		return;
	} else if (type == QStringLiteral("panelForget")) {
		key = panelKey();
		this->standing.remove(key);
		this->standingOrder.removeOne(key);
		return;
	} else if (type == QStringLiteral("reservation")) {
		key = QStringLiteral("reservation:") + QString::number(command.value(QStringLiteral("h")).toInteger());
	} else if (type == QStringLiteral("reservationClear")) {
		key = QStringLiteral("reservation:") + QString::number(command.value(QStringLiteral("h")).toInteger());
		this->standing.remove(key);
		this->standingOrder.removeOne(key);
		return;
	} else if (type == QStringLiteral("blurZones")) {
		key = QStringLiteral("blurzones:") + QString::number(command.value(QStringLiteral("id")).toInteger());
		if (command.value(QStringLiteral("r")).toArray().isEmpty()) {
			this->standing.remove(key);
			this->standingOrder.removeOne(key);
			return;
		}
	} else if (type == QStringLiteral("hyprConfig")) {
		key = type;
	} else if (type == QStringLiteral("touchpad") || type == QStringLiteral("workspaceWheel")
	           || type == QStringLiteral("fullscreenApp") || type == QStringLiteral("superDragSuspended")
	           || type == QStringLiteral("taskbarHidden")
	           || type == QStringLiteral("shellMouseHook"))
	{
		key = type;
	} else {
		return;
	}
	if (!this->standing.contains(key)) this->standingOrder.append(key);
	this->standing.insert(key, stored);
}

void WmMirror::reconnected() {
	if (!this->everConnected) {
		this->everConnected = true;
		return;
	}
	this->stale = QSet<HWND>(this->byHwnd.keyBegin(), this->byHwnd.keyEnd());
	for (const auto& key: this->standingOrder) this->channel->send(this->standing.value(key));
}

void WmMirror::dropWindow(HWND hwnd) {
	auto* window = this->byHwnd.take(hwnd);
	if (window == nullptr) return;
	this->mWindows.removeOne(window);
	if (this->mActive == window) this->mActive = nullptr;
	emit this->windowRemoved(window);
	window->deleteLater();
}

void WmMirror::workAreaChanged(bool evenWhenTilingOff) {
	this->send({{QStringLiteral("t"), QStringLiteral("workArea")}, {QStringLiteral("off"), evenWhenTilingOff}});
}

void WmMirror::setSuperDragSuspended(bool suspended) {
	this->send({{QStringLiteral("t"), QStringLiteral("superDragSuspended")}, {QStringLiteral("v"), suspended}});
}

void WmMirror::setTaskbarHidden(bool hidden) {
	this->send({{QStringLiteral("t"), QStringLiteral("taskbarHidden")}, {QStringLiteral("v"), hidden}});
}

void WmMirror::setPanelReservation(HWND hwnd, const QRect& monitor, UINT edge, const QRect& reserved) {
	this->send({
	    {QStringLiteral("t"), QStringLiteral("reservation")},
	    {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(hwnd))},
	    {QStringLiteral("m"), QCborArray {monitor.x(), monitor.y(), monitor.width(), monitor.height()}},
	    {QStringLiteral("e"), static_cast<qint64>(edge)},
	    {QStringLiteral("r"), QCborArray {reserved.x(), reserved.y(), reserved.width(), reserved.height()}},
	});
}

void WmMirror::clearPanelReservation(HWND hwnd) {
	this->send({
	    {QStringLiteral("t"), QStringLiteral("reservationClear")},
	    {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(hwnd))},
	});
}

void WmMirror::enableWorkspaceWheel() { this->send({{QStringLiteral("t"), QStringLiteral("workspaceWheel")}}); }

void WmMirror::panelAdded(const QCborMap& panel) {
	auto command = panel;
	command.insert(QStringLiteral("t"), QStringLiteral("panelAdd"));
	this->send(command);
}

void WmMirror::panelRemoved(qint64 id) {
	this->send({{QStringLiteral("t"), QStringLiteral("panelRemove")}, {QStringLiteral("id"), id}});
}

void WmMirror::panelForgotten(qint64 id) {
	this->send({{QStringLiteral("t"), QStringLiteral("panelForget")}, {QStringLiteral("id"), id}});
}

void WmMirror::stackPanel(const QCborMap& panel) {
	auto command = panel;
	command.insert(QStringLiteral("t"), QStringLiteral("panelStack"));
	this->send(command);
}

void WmMirror::watchSettings(const QString& group) {
	this->send({{QStringLiteral("t"), QStringLiteral("watchSettings")}, {QStringLiteral("g"), group}});
}

void WmMirror::dispatch(const QString& request) {
	this->send({{QStringLiteral("t"), QStringLiteral("dispatch")}, {QStringLiteral("r"), request}});
}

void WmMirror::mouseHookInstalled() { this->send({{QStringLiteral("t"), QStringLiteral("shellMouseHook")}}); }

void WmMirror::relayout() { this->send({{QStringLiteral("t"), QStringLiteral("relayout")}}); }

void WmMirror::expectBarSpace(const QString& screenName, bool top, int reserved) {
	this->send({
	    {QStringLiteral("t"), QStringLiteral("expectBarSpace")},
	    {QStringLiteral("screen"), screenName},
	    {QStringLiteral("top"), top},
	    {QStringLiteral("reserved"), reserved},
	});
}

void WmMirror::setTouchpadFingers(bool four, bool three) {
	this->send({{QStringLiteral("t"), QStringLiteral("touchpad")}, {QStringLiteral("four"), four}, {QStringLiteral("three"), three}});
}

void WmMirror::simulateSwipe(double distance, int durationMs) {
	this->send({
	    {QStringLiteral("t"), QStringLiteral("simulateSwipe")},
	    {QStringLiteral("distance"), distance},
	    {QStringLiteral("ms"), durationMs},
	});
}

void WmMirror::setFullscreenAppActive(bool active) {
	this->send({{QStringLiteral("t"), QStringLiteral("fullscreenApp")}, {QStringLiteral("v"), active}});
}

MirrorWindow* WmMirror::windowAt(const QCborValue& address) const {
	return this->byHwnd.value(hwndFrom(address));
}

WmMirror::LayerRule WmMirror::layerRule(const QString& ns) const {
	auto result = LayerRule();
	for (const auto& rule: this->mLayerRules) {
		if (rule.regex.match(ns).hasMatch() == rule.negative) continue;
		if (rule.blur.has_value()) result.blur = *rule.blur;
		if (rule.ignoreAlpha.has_value()) result.ignoreAlpha = rule.ignoreAlpha;
	}
	return result;
}

void WmMirror::apply(const QCborMap& message) {
	auto type = message.value(QStringLiteral("t")).toString();
	auto address = message.value(QStringLiteral("w"));

	if (type == QStringLiteral("set")) {
		if (auto* window = this->windowAt(address)) window->apply(message);
	} else if (type == QStringLiteral("add")) {
		auto* hwnd = hwndFrom(address);
		this->stale.remove(hwnd);
		if (auto* known = this->byHwnd.value(hwnd)) {
			known->apply(message);
			return;
		}
		auto* window = new MirrorWindow(this, hwnd);
		window->apply(message);
		this->mWindows.append(window);
		this->byHwnd.insert(hwnd, window);
		emit this->windowAdded(window);
	} else if (type == QStringLiteral("remove")) {
		this->dropWindow(hwndFrom(address));
	} else if (type == QStringLiteral("ready")) {
		const auto gone = std::exchange(this->stale, {});
		for (auto* hwnd: gone) this->dropWindow(hwnd);
	} else if (type == QStringLiteral("active")) {
		auto* window = this->windowAt(address);
		if (window == this->mActive) return;
		this->mActive = window;
		emit this->activeWindowChanged();
	} else if (type == QStringLiteral("flushed")) {
		emit this->flushed();
	} else if (type == QStringLiteral("moveSizeStarted")) {
		emit this->moveSizeStarted(this->windowAt(address));
	} else if (type == QStringLiteral("moveSizeEnded")) {
		emit this->moveSizeEnded(this->windowAt(address));
	} else if (type == QStringLiteral("foreground")) {
		emit this->foregroundChanged(
		    hwndFrom(message.value(QStringLiteral("h"))),
		    static_cast<quint32>(message.value(QStringLiteral("time")).toInteger())
		);
	} else if (type == QStringLiteral("shown")) {
		auto shown = static_cast<qsizetype>(message.value(QStringLiteral("i")).toInteger());
		if (shown == this->mShown) return;
		this->mShown = shown;
		emit this->shownChanged();
	} else if (type == QStringLiteral("desktops")) {
		QList<Desktop> list;
		for (const auto& entry: message.value(QStringLiteral("list")).toArray()) {
			const auto pair = entry.toArray();
			list.append({.id = pair.at(0).toString(), .name = pair.at(1).toString()});
		}
		const auto current = static_cast<qsizetype>(message.value(QStringLiteral("cur")).toInteger());
		const auto accessor = message.value(QStringLiteral("acc")).toBool();
		const auto listChanged = list != this->mDesktops;
		const auto currentChanged = current != this->mCurrentDesktop;
		const auto accessorReady = accessor && !this->mDesktopAccessor;
		this->mDesktops = list;
		this->mCurrentDesktop = current;
		this->mDesktopAccessor = accessor;
		if (listChanged) emit this->desktopsChanged();
		if (currentChanged) emit this->currentDesktopChanged();
		if (accessorReady) emit this->desktopAccessorReady();
	} else if (type == QStringLiteral("special")) {
		this->mSpecialMonitor = reinterpret_cast<HMONITOR>( // NOLINT
		    static_cast<quintptr>(message.value(QStringLiteral("mon")).toInteger())
		);
		this->mSpecialShown = message.value(QStringLiteral("shown")).toBool();
		if (message.value(QStringLiteral("initial")).toBool()) return;
		emit this->specialShownChanged();
	} else if (type == QStringLiteral("members")) {
		emit this->specialMembershipChanged();
	} else if (type == QStringLiteral("tiling")) {
		emit this->windowTilingChanged(this->windowAt(address));
	} else if (type == QStringLiteral("layout")) {
		emit this->layoutApplied();
	} else if (type == QStringLiteral("setting")) {
		auto key = message.value(QStringLiteral("k")).toString();
		auto value = message.value(QStringLiteral("v")).toVariant();
		auto known = this->settings.contains(key);
		auto differs = !known || this->settings.value(key) != value;
		this->settings.insert(key, value);
		if (message.value(QStringLiteral("changed")).toBool() || (known && differs)) emit this->settingChanged(key);
	} else if (type == QStringLiteral("verticalSwiped")) {
		emit this->verticalSwiped();
	} else if (type == QStringLiteral("pinched")) {
		emit this->pinched();
	} else if (type == QStringLiteral("panelLayer")) {
		emit this->panelLayerRequested(message.value(QStringLiteral("id")).toInteger());
	} else if (type == QStringLiteral("binds")) {
		QList<QCborMap> list;
		for (const auto& entry: message.value(QStringLiteral("list")).toArray()) list.append(entry.toMap());
		this->mBinds = list;
		this->mBindsKnown = true;
		this->mHyprConfigLoaded = message.value(QStringLiteral("loaded")).toBool();
		this->mBindsOwnedByWm = message.value(QStringLiteral("owner")).toString() == QStringLiteral("wm");
		this->mHyprConfigPath = message.value(QStringLiteral("path")).toString();
		emit this->hyprlandBindsChanged();
	} else if (type == QStringLiteral("layerRules")) {
		QList<StoredLayerRule> rules;
		for (const auto& entry: message.value(QStringLiteral("list")).toArray()) {
			const auto rule = entry.toMap();
			auto pattern = QString();
			for (const auto& pair: rule.value(QStringLiteral("match")).toArray())
				if (pair.toArray().at(0).toString() == QStringLiteral("namespace")) pattern = pair.toArray().at(1).toString();
			if (pattern.isEmpty()) continue;
			auto stored = StoredLayerRule();
			// As Hyprland: the whole namespace must match, and "negative:" turns the match around.
			if (pattern.startsWith(QStringLiteral("negative:"))) {
				stored.negative = true;
				pattern = pattern.mid(9);
			}
			stored.regex = QRegularExpression(QRegularExpression::anchoredPattern(pattern));
			if (!stored.regex.isValid()) continue;
			for (const auto& pair: rule.value(QStringLiteral("fx")).toArray()) {
				const auto key = pair.toArray().at(0).toString();
				const auto value = pair.toArray().at(1).toString().trimmed().toLower();
				if (key == QStringLiteral("blur")) {
					stored.blur = value == QStringLiteral("true") || value == QStringLiteral("1") || value == QStringLiteral("on")
					           || value == QStringLiteral("yes");
				} else if (key == QStringLiteral("ignore_alpha")) {
					auto ok = false;
					const auto alpha = value.toDouble(&ok);
					if (ok) stored.ignoreAlpha = std::clamp(alpha, 0.0, 1.0);
				}
			}
			rules.append(stored);
		}
		this->mLayerRules = rules;
		emit this->layerRulesChanged();
	} else if (type == QStringLiteral("wallBlur")) {
		QList<WallpaperBlur> pictures;
		for (const auto& entry: message.value(QStringLiteral("list")).toArray()) {
			const auto picture = entry.toMap();
			const auto rect = picture.value(QStringLiteral("mon")).toArray();
			if (rect.size() != 4) continue;
			pictures.append({
			    .monitor = QRect(
			        static_cast<int>(rect.at(0).toInteger()),
			        static_cast<int>(rect.at(1).toInteger()),
			        static_cast<int>(rect.at(2).toInteger()),
			        static_cast<int>(rect.at(3).toInteger())
			    ),
			    .handle = static_cast<quintptr>(picture.value(QStringLiteral("h")).toInteger()),
			    .painted = picture.value(QStringLiteral("n")).toInteger(),
			});
		}
		if (pictures == this->mWallpaperBlur) return;
		this->mWallpaperBlur = pictures;
		emit this->wallpaperBlurChanged();
	} else if (type == QStringLiteral("windowExe")) {
		ShellBridge::instance()->noteWindowExe(
		    message.value(QStringLiteral("app")).toString(),
		    message.value(QStringLiteral("exe")).toString()
		);
	} else if (type == QStringLiteral("windowClass")) {
		ShellBridge::instance()->noteWindowClass(
		    message.value(QStringLiteral("class")).toString(),
		    message.value(QStringLiteral("app")).toString(),
		    message.value(QStringLiteral("exe")).toString()
		);
	} else if (type == QStringLiteral("global")) {
		const auto name = message.value(QStringLiteral("name")).toString();
		if (message.contains(QStringLiteral("pressed"))) {
			ShellBridge::instance()->globalKey(name, message.value(QStringLiteral("pressed")).toBool());
		} else {
			ShellBridge::instance()->triggerGlobal(name);
		}
	} else if (type == QStringLiteral("exec")) {
		ShellBridge::instance()->exec(message.value(QStringLiteral("line")).toString());
	} else if (type == QStringLiteral("screenZoom")) {
		ShellBridge::instance()->screenZoom(message.value(QStringLiteral("action")).toString());
	} else if (type == QStringLiteral("submap")) {
		ShellBridge::instance()->submap(message.value(QStringLiteral("name")).toString());
	}
}

} // namespace qs::windows
