#include "menu.hpp"

#include <string>

#include <qt_windows.h>
#include <tlhelp32.h>

#include <qlogging.h>
#include <qloggingcategory.h>
#include <qnamespace.h>
#include <qobject.h>
#include <qstring.h>

#include "../../../core/logcat.hpp"
#include "item.hpp"
#include "own_menu.hpp"
#include "tray_menu_link.hpp"

namespace qs::windows::services::systray {

namespace {

QS_LOGGING_CATEGORY(logTrayMenu, "quickshell.windows.systray.menu");

constexpr int REPORT_TIMEOUT_MS = 1500;
constexpr ULONGLONG TRACE_MAX_BYTES = 4ULL * 1024 * 1024;
constexpr int UNCONFIRMED_TIMEOUT_MS = 700;
constexpr int STARVED_RETRY_MS = 250;
constexpr int MAX_DEPTH = 8;
constexpr int MAX_ATTEMPTS = 2;
constexpr qsizetype MAX_FAMILY = 16;
constexpr const wchar_t* SINK_CLASS = L"RiceportTrayMenuSink";

QList<DWORD> processFamily(DWORD root) {
	QList<DWORD> family {root};
	auto* snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE) return family;
	QList<PROCESSENTRY32W> processes;
	PROCESSENTRY32W entry {.dwSize = sizeof(PROCESSENTRY32W)};
	if (Process32FirstW(snapshot, &entry) != FALSE) {
		do {
			processes.append(entry);
		} while (Process32NextW(snapshot, &entry) != FALSE);
	}
	CloseHandle(snapshot);
	for (qsizetype i = 0; i < family.size() && family.size() < MAX_FAMILY; i++) {
		for (const auto& process: processes) {
			if (process.th32ParentProcessID != family.at(i) || process.th32ProcessID == family.at(i)) continue;
			if (!family.contains(process.th32ProcessID) && family.size() < MAX_FAMILY) {
				family.append(process.th32ProcessID);
			}
		}
	}
	return family;
}

} // namespace

QString cleanMenuText(const QString& text) {
	auto visible = text;
	auto tab = visible.indexOf(u'\t');
	if (tab != -1) visible.truncate(tab);

	QString clean;
	clean.reserve(visible.size());
	for (qsizetype i = 0; i < visible.size(); i++) {
		if (visible.at(i) != u'&') {
			clean.append(visible.at(i));
			continue;
		}
		if (i + 1 < visible.size() && visible.at(i + 1) == u'&') {
			clean.append(u'&');
			i++;
		}
	}
	return clean.trimmed();
}

QList<TrayMenuItemData> readMenuItems(HMENU menu) {
	QList<TrayMenuItemData> items;
	const auto count = GetMenuItemCount(menu);
	for (int i = 0; i < count; i++) {
		MENUITEMINFOW info {};
		info.cbSize = sizeof(info);
		info.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING;
		if (GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info) == FALSE) continue;

		QString text;
		if (info.cch > 0) {
			std::wstring buffer(info.cch + 1, L'\0');
			info.dwTypeData = buffer.data();
			info.cch++;
			if (GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info) != FALSE) {
				text = QString::fromWCharArray(buffer.c_str());
			}
		}

		items.append(TrayMenuItemData {
		    .text = cleanMenuText(text),
		    .separator = (info.fType & MFT_SEPARATOR) != 0,
		    .enabled = (info.fState & MFS_DISABLED) == 0,
		    .radio = (info.fType & MFT_RADIOCHECK) != 0,
		    .checked = (info.fState & MFS_CHECKED) != 0,
		    .id = info.wID,
		    .submenu = info.hSubMenu,
		});
	}
	return items;
}

TrayMenuEntry::TrayMenuEntry(
    TrayMenu* owner,
    QObject* parent,
    HMENU parentMenu,
    int position,
    const TrayMenuItemData& data
)
    : menu::QsMenuEntry(parent)
    , owner(owner)
    , parentMenu(parentMenu)
    , position(position)
    , data(data) {
	QObject::connect(this, &menu::QsMenuEntry::triggered, this, [this]() {
		if (this->data.separator || !this->data.enabled || this->data.submenu != nullptr || this->hasChildren()) return;
		this->owner->choose(this);
	});
}

menu::QsMenuButtonType::Enum TrayMenuEntry::buttonType() const {
	if (this->data.radio) return menu::QsMenuButtonType::RadioButton;
	if (this->data.checked || this->data.checkable) return menu::QsMenuButtonType::CheckBox;
	return menu::QsMenuButtonType::None;
}

Qt::CheckState TrayMenuEntry::checkState() const {
	return this->data.checked ? Qt::Checked : Qt::Unchecked;
}

ObjectModel<menu::QsMenuEntry>* TrayMenuEntry::children() {
	return reinterpret_cast<ObjectModel<menu::QsMenuEntry>*>(&this->mChildren); // NOLINT
}

void TrayMenuEntry::fill(HMENU menu, int depth) {
	if (menu == nullptr || depth > MAX_DEPTH) return;
	const auto items = readMenuItems(menu);
	for (qsizetype i = 0; i < items.size(); i++) {
		auto* entry = new TrayMenuEntry(this->owner, this, menu, static_cast<int>(i), items.at(i));
		if (items.at(i).submenu != nullptr) entry->fill(items.at(i).submenu, depth + 1);
		this->mChildren.insertObject(entry);
	}
}

void TrayMenuEntry::fill(const QList<OwnMenuItem>& items) {
	for (qsizetype i = 0; i < items.size(); i++) {
		const auto& item = items.at(i);
		auto* entry = new TrayMenuEntry(
		    this->owner,
		    this,
		    nullptr,
		    static_cast<int>(i),
		    TrayMenuItemData {
		        .text = item.text,
		        .separator = item.separator,
		        .enabled = item.enabled,
		        .radio = item.radio,
		        .checked = item.checked,
		        .checkable = item.checkable,
		    }
		);
		entry->fill(item.children);
		this->mChildren.insertObject(entry);
	}
}

TrayMenu::TrayMenu(SystemTrayItem* item): menu::QsMenuHandle(item), item(item) {
	this->timeout.setSingleShot(true);
	this->timeout.setInterval(REPORT_TIMEOUT_MS);
	QObject::connect(&this->timeout, &QTimer::timeout, this, &TrayMenu::onTimeout);
	this->retry.setSingleShot(true);
	this->retry.setInterval(STARVED_RETRY_MS);
	QObject::connect(&this->retry, &QTimer::timeout, this, &TrayMenu::onRetry);
}

TrayMenu::~TrayMenu() {
	if (this->seq != 0) traymenu::answer(this->seq, nullptr, -1, 0);
	this->ownBusy = false;
	this->closeOwnMenu();
	TrayMenuBridge::instance()->stopWaiting(this);
}

DWORD TrayMenu::ownerPid() const {
	DWORD pid = 0;
	GetWindowThreadProcessId(this->item->ownerWindow(), &pid);
	return pid;
}

menu::QsMenuEntry* TrayMenu::menu() { return this->root; }

void TrayMenu::refHandle() {
	this->refcount++;
	if (this->refcount == 1) {
		this->attempts = 0;
		this->request();
	}
}

void TrayMenu::unrefHandle() {
	if (this->refcount == 0) return;
	this->refcount--;
	if (this->refcount != 0) return;
	if (!this->pendingChoice.isEmpty() && this->waiting) {
		this->clear();
		return;
	}
	this->pendingChoice.clear();
	this->finish();
	this->clear();
}

void TrayMenu::request() {
	if (this->waiting || this->seq != 0 || this->ownWindow != nullptr) return;
	if (!TrayMenuBridge::instance()->ready() || !traymenu::available()) {
		qCInfo(logTrayMenu) << "Tray menus can't be read: the park DLL isn't there";
		return;
	}

	const auto pid = this->ownerPid();
	if (pid == 0 || !this->item->hasCallback()) return;

	TrayMenuBridge::instance()->takeOver(this);
	this->waiting = true;
	this->attempts++;
	this->family = processFamily(pid);
	traymenu::prepareFor(this->item->ownerWindow());
	TrayMenuBridge::instance()->wait(this);
	traymenu::wantFamily(pid, this->family.constData(), static_cast<int>(this->family.size()));
	this->otherVersion = this->attempts > 1 && !this->item->versionConfirmed();
	this->item->requestMenu(this->otherVersion);
	this->timeout.setInterval(this->item->versionConfirmed() ? REPORT_TIMEOUT_MS : UNCONFIRMED_TIMEOUT_MS);
	this->timeout.start();
	qCDebug(logTrayMenu) << "Asked" << this->item->executable() << "for its menu, version" << this->item->iconVersion();
}

void TrayMenu::onTimeout() {
	if (!this->waiting) return;
	this->waiting = false;
	TrayMenuBridge::instance()->stopWaiting(this);
	if (this->attempts < MAX_ATTEMPTS && (this->refcount != 0 || !this->pendingChoice.isEmpty())) {
		qCDebug(logTrayMenu) << this->item->executable() << "didn't answer, asking again"
		                     << (this->item->versionConfirmed() ? "" : "in the other message format");
		this->request();
		return;
	}
	this->pendingChoice.clear();
	qCInfo(logTrayMenu) << this->item->executable() << "didn't hand over its menu in time";
}

void TrayMenu::answered() {
	if (!this->otherVersion) return;
	this->otherVersion = false;
	this->item->flipVersion();
	qCDebug(logTrayMenu) << this->item->executable() << "answered in the other message format, version now"
	                     << this->item->iconVersion();
}

void TrayMenu::onRetry() {
	if (this->refcount == 0 || this->root != nullptr || this->waiting || this->ownWindow != nullptr) return;
	if (TrayMenuBridge::instance()->busyFor(this)) {
		this->retry.start();
		return;
	}
	qCDebug(logTrayMenu) << "Menu of" << this->item->executable() << "was cut short and is still shown, asking again";
	this->attempts = 0;
	this->request();
}

void TrayMenu::onReport(LONG reportSeq, HMENU menu) {
	this->timeout.stop();
	this->waiting = false;
	this->answered();

	if (this->refcount == 0 && this->pendingChoice.isEmpty()) {
		traymenu::answer(reportSeq, nullptr, -1, 0);
		return;
	}

	this->seq = reportSeq;
	this->clear();
	this->root = new TrayMenuEntry(this, this, nullptr, -1, TrayMenuItemData {});
	this->root->fill(menu, 0);
	qCDebug(logTrayMenu) << "Read" << this->root->children()->valueList().size() << "entries from"
	                     << this->item->executable();

	this->applyPendingChoice();

	if (this->refcount == 0) {
		this->finish();
		this->clear();
		return;
	}

	emit this->menuChanged();
}

void TrayMenu::applyPendingChoice() {
	if (this->pendingChoice.isEmpty() || this->root == nullptr) return;
	auto path = this->pendingChoice;
	this->pendingChoice.clear();
	TrayMenuEntry* entry = this->root;
	for (auto index: path) {
		auto list = entry->children()->valueList();
		if (index < 0 || index >= list.size()) {
			entry = nullptr;
			break;
		}
		entry = static_cast<TrayMenuEntry*>(list.at(index)); // NOLINT
	}
	if (entry != nullptr && entry != this->root) this->choose(entry);
	else this->finish();
}

void TrayMenu::choose(TrayMenuEntry* entry) {
	QList<int> path;
	for (auto* at = entry; at != nullptr && at->position >= 0; at = qobject_cast<TrayMenuEntry*>(at->parent())) {
		path.prepend(at->position);
	}

	const auto own = entry->parentMenu == nullptr;
	if (own && this->ownBusy) return;
	if (own && this->ownWindow != nullptr && IsWindowVisible(this->ownWindow) != FALSE) {
		qCDebug(logTrayMenu) << "Chose" << entry->data.text << "at" << path << "in the menu"
		                     << this->item->executable() << "draws itself";
		this->chooseOwn(path);
		return;
	}
	if (own) {
		this->ownWindow = nullptr;
		this->ownToken++;
	}

	if (own || this->seq == 0) {
		this->pendingChoice = path;
		this->attempts = 0;
		qCDebug(logTrayMenu) << "Menu of" << this->item->executable() << "is being asked again, choice"
		                     << entry->data.text << "waits for it";
		this->request();
		return;
	}

	const auto pid = this->ownerPid();
	if (pid != 0) AllowSetForegroundWindow(pid);
	traymenu::answer(this->seq, entry->parentMenu, entry->position, entry->data.id);
	qCDebug(logTrayMenu) << "Chose" << entry->data.text << "id" << entry->data.id << "position"
	                     << entry->position << "in" << this->item->executable() << "seq" << this->seq;
	this->seq = 0;
}

void TrayMenu::ownMenuShown(HWND window) {
	this->timeout.stop();
	this->waiting = false;
	TrayMenuBridge::instance()->stopWaiting(this);
	this->answered();
	this->ownWindow = window;
	const auto token = ++this->ownToken;
	qCDebug(logTrayMenu) << this->item->executable() << "draws its own menu, reading it";
	QPointer<TrayMenu> self(this);
	OwnMenuReader::instance()->read(window, [self, token](const QList<OwnMenuItem>& items) {
		if (self == nullptr || self->ownToken != token) return;
		self->onOwnMenuRead(items);
	});
}

void TrayMenu::onOwnMenuRead(const QList<OwnMenuItem>& items) {
	if (items.isEmpty()) {
		qCInfo(logTrayMenu) << "The menu" << this->item->executable() << "draws itself can't be read";
		this->pendingChoice.clear();
		this->closeOwnMenu();
		if (this->refcount != 0) this->retry.start();
		return;
	}
	if (this->refcount == 0 && this->pendingChoice.isEmpty()) {
		this->closeOwnMenu();
		return;
	}

	this->clear();
	this->root = new TrayMenuEntry(this, this, nullptr, -1, TrayMenuItemData {});
	this->root->fill(items);
	qCDebug(logTrayMenu) << "Read" << items.size() << "entries from the menu" << this->item->executable()
	                     << "draws itself";

	this->applyPendingChoice();

	if (this->refcount == 0) {
		this->finish();
		this->clear();
		return;
	}

	emit this->menuChanged();
}

void TrayMenu::chooseOwn(const QList<int>& path) {
	this->ownBusy = true;
	for (auto pid: this->family) AllowSetForegroundWindow(pid);
	const auto token = this->ownToken;
	QPointer<TrayMenu> self(this);
	OwnMenuReader::instance()->choose(this->ownWindow, path, [self, token, path](bool ok) {
		if (self == nullptr) return;
		self->ownBusy = false;
		if (!ok) qCInfo(logTrayMenu) << "Could not press" << path << "in the menu" << self->item->executable() << "draws itself";
		if (self->ownToken == token) self->closeOwnMenu();
	});
}

void TrayMenu::closeOwnMenu() {
	if (this->ownBusy || this->ownWindow == nullptr) return;
	SendNotifyMessageW(this->ownWindow, traymenu::ownCloseMessage(), 0, 0);
	traymenu::releaseOwnMenu();
	qCDebug(logTrayMenu) << "Closed the hidden menu of" << this->item->executable();
	this->ownWindow = nullptr;
	this->ownToken++;
}

void TrayMenu::preempt() {
	this->finish();
	if (this->refcount != 0 && this->root == nullptr) this->retry.start();
}

void TrayMenu::finish() {
	this->retry.stop();
	this->timeout.stop();
	if (this->waiting) {
		this->waiting = false;
		TrayMenuBridge::instance()->stopWaiting(this);
	}
	if (this->seq != 0) {
		traymenu::answer(this->seq, nullptr, -1, 0);
		this->seq = 0;
	}
	this->closeOwnMenu();
}

void TrayMenu::clear() {
	if (this->root == nullptr) return;
	auto* old = this->root;
	this->root = nullptr;
	emit this->menuChanged();
	old->deleteLater();
}

TrayMenuBridge* TrayMenuBridge::instance() {
	static auto* bridge = new TrayMenuBridge();
	return bridge;
}

// The apps append to it themselves, so it only turns over here, as the shell starts.
static void turnOverTrace() {
	wchar_t path[MAX_PATH] {};
	wchar_t old[MAX_PATH] {};
	if (ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Riceport\\logs\\traymenu-dll.log", path, MAX_PATH) == 0) return;
	if (ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Riceport\\logs\\traymenu-dll.old.log", old, MAX_PATH) == 0) return;
	WIN32_FILE_ATTRIBUTE_DATA data {};
	if (GetFileAttributesExW(path, GetFileExInfoStandard, &data) == FALSE) return;
	const auto size = (static_cast<ULONGLONG>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
	if (size > TRACE_MAX_BYTES) MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
}

TrayMenuBridge::TrayMenuBridge() {
	auto* instance = GetModuleHandleW(nullptr);
	WNDCLASSEXW windowClass {};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.lpfnWndProc = &TrayMenuBridge::windowProc;
	windowClass.hInstance = instance;
	windowClass.lpszClassName = SINK_CLASS;
	RegisterClassExW(&windowClass);

	this->sink =
	    CreateWindowExW(0, SINK_CLASS, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
	if (this->sink == nullptr) {
		qCWarning(logTrayMenu) << "Could not create the tray menu window:" << GetLastError();
		return;
	}
	traymenu::setSink(this->sink);
	turnOverTrace();
	traymenu::setTrace(logTrayMenu().isDebugEnabled());
}

LRESULT CALLBACK TrayMenuBridge::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	if (msg == traymenu::reportMessage()) {
		instance()->onReport(static_cast<LONG>(wParam), reinterpret_cast<HMENU>(lParam)); // NOLINT
		return 0;
	}
	if (msg == traymenu::ownMenuMessage()) {
		instance()->onOwnMenu(static_cast<DWORD>(wParam), reinterpret_cast<HWND>(lParam)); // NOLINT
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void TrayMenuBridge::wait(TrayMenu* menu) {
	if (this->waiting != nullptr && this->waiting != menu) this->waiting->preempt();
	this->waiting = menu;
}

void TrayMenuBridge::takeOver(TrayMenu* menu) {
	auto* previous = this->holder.data();
	this->holder = menu;
	if (previous != nullptr && previous != menu) previous->preempt();
}

bool TrayMenuBridge::busyFor(TrayMenu* menu) const {
	auto* current = this->holder.data();
	return current != nullptr && current != menu && current->inUse();
}

void TrayMenuBridge::stopWaiting(TrayMenu* menu) {
	if (this->waiting == menu) this->waiting = nullptr;
}

void TrayMenuBridge::onOwnMenu(DWORD pid, HWND window) {
	auto* target = this->waiting.data();
	if (target == nullptr || !target->inFamily(pid)) {
		qCDebug(logTrayMenu) << "Nobody asked for the menu of process" << pid << "closing it";
		SendNotifyMessageW(window, traymenu::ownCloseMessage(), 0, 0);
		return;
	}
	this->waiting = nullptr;
	target->ownMenuShown(window);
}

void TrayMenuBridge::onReport(LONG reportSeq, HMENU menu) {
	traymenu::Report report;
	if (!traymenu::active(reportSeq, &report)) return;

	DWORD pid = 0;
	GetWindowThreadProcessId(report.owner, &pid);

	auto* target = this->waiting.data();
	this->waiting = nullptr;
	if (target == nullptr || pid != target->ownerPid()) {
		qCDebug(logTrayMenu) << "Nobody asked for the menu of process" << pid;
		traymenu::answer(reportSeq, nullptr, -1, 0);
		return;
	}
	target->onReport(reportSeq, menu);
}

} // namespace qs::windows::services::systray
