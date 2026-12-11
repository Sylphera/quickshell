#include "item.hpp"

#include <algorithm>

#include <qt_windows.h>
#include <shellapi.h>

#include <qimage.h>
#include <qlogging.h>
#include <qloggingcategory.h>
#include <qnamespace.h>
#include <qpainter.h>
#include <qobject.h>
#include <qpixmap.h>
#include <qsize.h>
#include <qstring.h>
#include <qtimer.h>
#include <qtypes.h>
#include <quuid.h>

#include "../../../core/logcat.hpp"
#include "../../appicon.hpp"
#include "hook.hpp"
#include "menu.hpp"
#include "tray_menu_link.hpp"
#include "menu_support.hpp"

namespace qs::windows::services::systray {

namespace {

QS_LOGGING_CATEGORY(logTrayItem, "quickshell.windows.systray");

constexpr int FALLBACK_ICON_SIZE = 32;
constexpr ULONGLONG PENDING_MAX_MS = 4000;
constexpr int REPLAY_DELAY_MS = 150;
constexpr int MENU_CHECK_MS = 3000;
constexpr int MENU_CHECKS = 20;
constexpr int MENU_RECHECK_MS = 5000;

} // namespace

QPixmap TrayIconImage::requestPixmap(const QString& /*id*/, QSize* size, const QSize& requestedSize) {
	auto pixmap = QPixmap::fromImage(this->image);

	if (!pixmap.isNull() && requestedSize.width() > 0 && requestedSize.height() > 0
	    && pixmap.size() != requestedSize)
	{
		const auto native = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
		const auto side = std::min({requestedSize.width(), requestedSize.height(), native});
		auto icon = pixmap.size() == QSize(side, side)
		              ? pixmap
		              : pixmap.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		pixmap = QPixmap(requestedSize);
		pixmap.fill(Qt::transparent);
		QPainter painter(&pixmap);
		painter.drawPixmap((requestedSize.width() - icon.width()) / 2, (requestedSize.height() - icon.height()) / 2, icon);
	}

	if (size != nullptr) *size = pixmap.size();
	return pixmap;
}

SystemTrayItem::SystemTrayItem(HWND hwnd, UINT uid, const QUuid& guid, QObject* parent)
    : QObject(parent)
    , hwnd(hwnd)
    , uid(uid)
    , guid(guid)
    , trayMenu(new TrayMenu(this)) {
	this->menuCheckTimer.setSingleShot(true);
	this->menuCheckTimer.setInterval(MENU_CHECK_MS);
	QObject::connect(&this->menuCheckTimer, &QTimer::timeout, this, &SystemTrayItem::refreshMenuSupport);
}

qs::menu::QsMenuHandle* SystemTrayItem::menu() const {
	return this->mHasMenu ? this->trayMenu : nullptr;
}

void SystemTrayItem::refreshMenuSupport() {
	DWORD pid = 0;
	GetWindowThreadProcessId(this->hwnd, &pid);

	const auto usable = !this->exePath.isEmpty();
	const auto hooked = usable && pid != 0 && (parkHookLoadedIn(pid) || traymenu::reachable(this->hwnd));
	const auto supported = usable && hooked;
	if (usable && !hooked && IsWindow(this->hwnd)) SendNotifyMessageW(this->hwnd, WM_NULL, 0, 0);

	if (usable && !hooked) {
		this->menuChecks++;
		this->menuCheckTimer.start(this->menuChecks < MENU_CHECKS ? MENU_CHECK_MS : MENU_RECHECK_MS);
	} else {
		this->menuCheckTimer.stop();
	}

	if (supported == this->mHasMenu) return;
	this->mHasMenu = supported;
	qCDebug(logTrayItem) << "Tray icon" << this->bId.value() << (supported ? "has" : "has no") << "menu";
	emit this->hasMenuChanged();
}

void SystemTrayItem::requestMenu(bool otherVersion) const {
	UINT version = this->version;
	if (otherVersion) version = version >= NOTIFYICON_VERSION_4 ? 0 : NOTIFYICON_VERSION_4;
	this->send(WM_RBUTTONDOWN, version);
	this->send(WM_RBUTTONUP, version);
	if (version >= NOTIFYICON_VERSION) this->send(WM_CONTEXTMENU, version);
}

bool SystemTrayItem::matches(HWND hwnd, UINT uid, const QUuid& guid) const {
	if (!guid.isNull() && guid == this->guid) return true;
	return hwnd != nullptr && hwnd == this->hwnd && uid == this->uid;
}

bool SystemTrayItem::ownerAlive() const { return IsWindow(this->hwnd) != 0; }

void SystemTrayItem::update(const TrayIconMessage& message) {
	auto hadCallback = this->hasCallback();

	if (message.hwnd != nullptr) {
		this->hwnd = message.hwnd;
		this->uid = message.uid;
	}

	if ((message.flags & NIF_GUID) != 0) this->guid = message.guid;
	if ((message.flags & NIF_MESSAGE) != 0) {
		this->callbackMessage = message.callbackMessage;
		if (message.message == NIM_ADD && !message.seeded) this->versionKnown = false;
	} else if (!hadCallback && message.message == NIM_MODIFY && !message.seeded
	           && message.callbackMessage >= WM_USER && message.callbackMessage <= 0xffff)
	{
		this->callbackMessage = message.callbackMessage;
		auto version = message.version;
		this->versionKnown = version == NOTIFYICON_VERSION || version == NOTIFYICON_VERSION_4;
		if (this->versionKnown) this->version = version;
	}

	if (message.message == NIM_SETVERSION) {
		this->version = message.version;
		this->versionKnown = true;
	}

	if ((message.flags & NIF_ICON) != 0) {
		this->image.image = message.icon;
		this->updateIconSource();
	}

	if ((message.flags & NIF_TIP) != 0) this->setTip(message.tip);

	if ((message.flags & NIF_STATE) != 0 && (message.stateMask & NIS_HIDDEN) != 0) {
		this->bStatus = (message.state & NIS_HIDDEN) != 0 ? Status::Passive : Status::Active;
	}

	if (!hadCallback && this->hasCallback() && this->pending != Pending::None) {
		QTimer::singleShot(REPLAY_DELAY_MS, this, &SystemTrayItem::replayPending);
	}
}

void SystemTrayItem::applyExplorerData(UINT callbackMessage, UINT version) {
	this->version = version;

	TrayIconMessage message;
	message.message = NIM_MODIFY;
	message.flags = NIF_MESSAGE;
	message.callbackMessage = callbackMessage;
	this->update(message);
}

void SystemTrayItem::refreshFromExplorer(const TrayIconMessage& message) {
	if (!message.icon.isNull() && message.icon != this->image.image) {
		this->image.image = message.icon;
		this->updateIconSource();
	}

	if (message.tip != this->tip) this->setTip(message.tip);
}

void SystemTrayItem::setTip(const QString& tip) {
	this->tip = tip;

	auto text = tip;
	text.remove(u'\r');

	auto newline = text.indexOf(u'\n');
	this->bTooltipTitle = newline == -1 ? text : text.first(newline);
	this->bTooltipDescription = newline == -1 ? QString() : text.sliced(newline + 1);
}

void SystemTrayItem::setIdentity(const QString& id, const QString& title, const QString& exePath) {
	this->bId = id;
	this->bTitle = title;
	this->exePath = exePath;
	this->menuChecks = 0;
	this->refreshMenuSupport();
	if (this->image.image.isNull()) this->updateIconSource();
}

void SystemTrayItem::updateIconSource() {
	if (this->image.image.isNull() && !this->exePath.isEmpty()) {
		this->image.image =
		    iconForKey(this->exePath, QSize(FALLBACK_ICON_SIZE, FALLBACK_ICON_SIZE)).toImage();
	}

	if (this->image.image.isNull()) {
		this->bIcon = QString();
		return;
	}

	this->image.imageChanged();
	this->bIcon = this->image.url();
}

void SystemTrayItem::allowForeground() const {
	DWORD pid = 0;
	GetWindowThreadProcessId(this->hwnd, &pid);
	if (pid != 0) AllowSetForegroundWindow(pid);
}

void SystemTrayItem::flipVersion() { this->version = this->version >= NOTIFYICON_VERSION_4 ? 0 : NOTIFYICON_VERSION_4; }

void SystemTrayItem::send(UINT event) const { this->send(event, this->version); }

void SystemTrayItem::send(UINT event, UINT version) const {
	if (this->callbackMessage == 0 || !this->ownerAlive()) return;

	WPARAM wParam = 0;
	LPARAM lParam = 0;

	if (version >= NOTIFYICON_VERSION_4) {
		POINT cursor {};
		GetCursorPos(&cursor);
		wParam = MAKEWPARAM(static_cast<WORD>(cursor.x), static_cast<WORD>(cursor.y));
		lParam = MAKELPARAM(static_cast<WORD>(event), static_cast<WORD>(this->uid));
	} else {
		wParam = this->uid;
		lParam = event;
	}

	SendNotifyMessageW(this->hwnd, this->callbackMessage, wParam, lParam);
}

void SystemTrayItem::activate() {
	auto now = GetTickCount64();
	auto doubleClick = this->lastActivate != 0 && now - this->lastActivate <= GetDoubleClickTime();
	this->lastActivate = doubleClick ? 0 : now;

	if (!this->hasCallback()) {
		this->hold(doubleClick && this->pending == Pending::Activate ? Pending::DoubleClick
		                                                            : Pending::Activate);
		return;
	}

	this->sendActivate(doubleClick);
}

void SystemTrayItem::secondaryActivate() {
	if (!this->hasCallback()) {
		this->hold(Pending::SecondaryActivate);
		return;
	}

	this->sendSecondaryActivate();
}

void SystemTrayItem::scroll(qint32 /*delta*/, bool /*horizontal*/) const {}

void SystemTrayItem::display(
    QObject* /*parentWindow*/,
    qint32 /*relativeX*/,
    qint32 /*relativeY*/
) {
	if (!this->hasCallback()) {
		this->hold(Pending::Display);
		return;
	}

	this->sendDisplay();
}

void SystemTrayItem::stopMenuRequests() {
	this->trayMenu->finish();
	DWORD pid = 0;
	GetWindowThreadProcessId(this->hwnd, &pid);
	if (pid != 0) traymenu::forget(pid);
}

void SystemTrayItem::sendActivate(bool doubleClick) {
	qCDebug(logTrayItem) << "Tray icon" << this->bId.value() << (doubleClick ? "double-clicked" : "clicked");
	this->stopMenuRequests();
	this->allowForeground();
	this->send(doubleClick ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN);
	this->send(WM_LBUTTONUP);
	if (this->version >= NOTIFYICON_VERSION) this->send(NIN_SELECT);
}

void SystemTrayItem::sendSecondaryActivate() {
	qCDebug(logTrayItem) << "Tray icon" << this->bId.value() << "middle-clicked";
	this->stopMenuRequests();
	this->allowForeground();
	this->send(WM_MBUTTONDOWN);
	this->send(WM_MBUTTONUP);
}

void SystemTrayItem::sendDisplay() {
	qCDebug(logTrayItem) << "Tray icon" << this->bId.value() << "asked to show its own menu";
	this->stopMenuRequests();
	this->allowForeground();
	this->send(WM_RBUTTONDOWN);
	this->send(WM_RBUTTONUP);
	if (this->version >= NOTIFYICON_VERSION) this->send(WM_CONTEXTMENU);
}

void SystemTrayItem::hold(Pending action) {
	this->pending = action;
	this->pendingAt = GetTickCount64();
	if (this->onCallbackNeeded) this->onCallbackNeeded();

	QTimer::singleShot(static_cast<int>(PENDING_MAX_MS), this, [this, at = this->pendingAt]() {
		if (this->pending == Pending::None || this->pendingAt != at || this->hasCallback()) return;

		qCInfo(logTrayItem) << "Tray icon" << this->bId.value()
		                    << "can't be clicked yet: its app didn't add it again when asked";
		this->pending = Pending::None;
	});
}

void SystemTrayItem::replayPending() {
	auto action = this->pending;
	this->pending = Pending::None;
	if (action == Pending::None || GetTickCount64() - this->pendingAt > PENDING_MAX_MS) return;

	switch (action) {
	case Pending::Activate: this->sendActivate(false); break;
	case Pending::DoubleClick:
		this->sendActivate(false);
		this->sendActivate(true);
		break;
	case Pending::SecondaryActivate: this->sendSecondaryActivate(); break;
	case Pending::Display: this->sendDisplay(); break;
	case Pending::None: break;
	}
}

} // namespace qs::windows::services::systray
