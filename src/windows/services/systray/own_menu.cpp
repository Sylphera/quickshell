#include "own_menu.hpp"

#include <utility>
#include <vector>

#include <qt_windows.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <qelapsedtimer.h>
#include <qlogging.h>
#include <qloggingcategory.h>
#include <qset.h>

#include "../../../core/logcat.hpp"
#include "menu.hpp"
#include "tray_menu_link.hpp"

namespace qs::windows::services::systray {

namespace {

QS_LOGGING_CATEGORY(logOwnMenu, "quickshell.windows.systray.ownmenu");

using Microsoft::WRL::ComPtr;

constexpr int MAX_DEPTH = 3;
constexpr int SUBMENU_WAIT_MS = 1000;
constexpr int SUBMENU_CLOSE_MS = 300;
constexpr int POLL_MS = 30;

IUIAutomation* automation() {
	thread_local ComPtr<IUIAutomation> instance;
	thread_local bool started = false;
	if (!started) {
		started = true;
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		if (FAILED(CoCreateInstance(
		        __uuidof(CUIAutomation),
		        nullptr,
		        CLSCTX_INPROC_SERVER,
		        IID_PPV_ARGS(&instance)
		    )))
		{
			qCWarning(logOwnMenu) << "UI Automation is not available";
		}
	}
	return instance.Get();
}

QSet<HWND> visibleWindowsOf(DWORD pid) {
	struct Search {
		DWORD pid;
		QSet<HWND> found;
	} search {.pid = pid};
	EnumWindows(
	    [](HWND hwnd, LPARAM data) -> BOOL {
		    auto* search = reinterpret_cast<Search*>(data); // NOLINT
		    DWORD owner = 0;
		    GetWindowThreadProcessId(hwnd, &owner);
		    if (owner == search->pid && IsWindowVisible(hwnd) != FALSE) search->found.insert(hwnd);
		    return TRUE;
	    },
	    reinterpret_cast<LPARAM>(&search) // NOLINT
	);
	return search.found;
}

HWND waitForNewWindow(DWORD pid, const QSet<HWND>& before) {
	QElapsedTimer clock;
	clock.start();
	while (clock.elapsed() < SUBMENU_WAIT_MS) {
		for (auto* hwnd: visibleWindowsOf(pid)) {
			if (!before.contains(hwnd)) return hwnd;
		}
		Sleep(POLL_MS);
	}
	return nullptr;
}

void waitForHidden(HWND hwnd) {
	QElapsedTimer clock;
	clock.start();
	while (clock.elapsed() < SUBMENU_CLOSE_MS && IsWindowVisible(hwnd) != FALSE) Sleep(POLL_MS);
}

ComPtr<IUIAutomationCondition> itemCondition(IUIAutomation* uia) {
	ComPtr<IUIAutomationCondition> result;
	for (CONTROLTYPEID type: {UIA_MenuItemControlTypeId, UIA_CheckBoxControlTypeId, UIA_RadioButtonControlTypeId,
	                          UIA_SeparatorControlTypeId})
	{
		VARIANT value {};
		value.vt = VT_I4;
		value.lVal = type;
		ComPtr<IUIAutomationCondition> one;
		if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, value, &one))) return nullptr;
		if (result == nullptr) {
			result = one;
			continue;
		}
		ComPtr<IUIAutomationCondition> both;
		if (FAILED(uia->CreateOrCondition(result.Get(), one.Get(), &both))) return nullptr;
		result = both;
	}
	return result;
}

std::vector<ComPtr<IUIAutomationElement>> itemsOf(IUIAutomation* uia, HWND window) {
	std::vector<ComPtr<IUIAutomationElement>> items;
	ComPtr<IUIAutomationElement> root;
	if (uia == nullptr || FAILED(uia->ElementFromHandle(window, &root)) || root == nullptr) return items;
	auto condition = itemCondition(uia);
	if (condition == nullptr) return items;
	ComPtr<IUIAutomationElementArray> found;
	if (FAILED(root->FindAll(TreeScope_Descendants, condition.Get(), &found)) || found == nullptr) return items;
	int length = 0;
	found->get_Length(&length);
	for (int i = 0; i < length; i++) {
		ComPtr<IUIAutomationElement> element;
		if (SUCCEEDED(found->GetElement(i, &element)) && element != nullptr) items.push_back(element);
	}
	return items;
}

QString nameOf(IUIAutomationElement* element) {
	BSTR name = nullptr;
	if (FAILED(element->get_CurrentName(&name)) || name == nullptr) return {};
	auto text = QString::fromWCharArray(name, static_cast<qsizetype>(SysStringLen(name)));
	SysFreeString(name);
	return text;
}

ComPtr<IUIAutomationExpandCollapsePattern> branchOf(IUIAutomationElement* element) {
	ComPtr<IUIAutomationExpandCollapsePattern> pattern;
	element->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&pattern));
	if (pattern == nullptr) return nullptr;
	ExpandCollapseState state = ExpandCollapseState_LeafNode;
	if (FAILED(pattern->get_CurrentExpandCollapseState(&state)) || state == ExpandCollapseState_LeafNode) return nullptr;
	return pattern;
}

OwnMenuItem describe(IUIAutomationElement* element) {
	OwnMenuItem item;
	CONTROLTYPEID type = 0;
	element->get_CurrentControlType(&type);
	item.separator = type == UIA_SeparatorControlTypeId;
	if (item.separator) return item;
	item.text = cleanMenuText(nameOf(element));
	BOOL enabled = TRUE;
	element->get_CurrentIsEnabled(&enabled);
	item.enabled = enabled != FALSE;
	item.radio = type == UIA_RadioButtonControlTypeId;

	ComPtr<IUIAutomationTogglePattern> toggle;
	element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&toggle));
	if (toggle != nullptr) {
		ToggleState state = ToggleState_Off;
		toggle->get_CurrentToggleState(&state);
		item.checked = state == ToggleState_On;
		item.checkable = type == UIA_CheckBoxControlTypeId || item.checked;
	}
	if (item.radio) {
		ComPtr<IUIAutomationSelectionItemPattern> selection;
		element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&selection));
		BOOL selected = FALSE;
		if (selection != nullptr && SUCCEEDED(selection->get_CurrentIsSelected(&selected))) item.checked = selected != FALSE;
	}
	item.branch = branchOf(element) != nullptr;
	return item;
}

HWND openBranch(IUIAutomationElement* element, DWORD pid) {
	auto pattern = branchOf(element);
	if (pattern == nullptr) return nullptr;
	const auto before = visibleWindowsOf(pid);
	if (FAILED(pattern->Expand())) return nullptr;
	return waitForNewWindow(pid, before);
}

QList<OwnMenuItem> readLevel(IUIAutomation* uia, HWND window, DWORD pid, int depth) {
	QList<OwnMenuItem> result;
	for (const auto& element: itemsOf(uia, window)) {
		auto item = describe(element.Get());
		if (item.branch && depth < MAX_DEPTH) {
			auto* sub = openBranch(element.Get(), pid);
			if (sub != nullptr) {
				item.children = readLevel(uia, sub, pid, depth + 1);
				if (auto pattern = branchOf(element.Get())) pattern->Collapse();
				waitForHidden(sub);
			}
		}
		qCDebug(logOwnMenu) << "Entry" << item.text << "separator" << item.separator << "enabled" << item.enabled
		                    << "checkable" << item.checkable << "radio" << item.radio << "checked" << item.checked
		                    << "children" << item.children.size() << "depth" << depth;
		result.append(item);
	}
	return result;
}

bool press(IUIAutomationElement* element) {
	ComPtr<IUIAutomationInvokePattern> invoke;
	element->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke));
	if (invoke != nullptr && SUCCEEDED(invoke->Invoke())) return true;
	ComPtr<IUIAutomationTogglePattern> toggle;
	element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&toggle));
	if (toggle != nullptr && SUCCEEDED(toggle->Toggle())) return true;
	ComPtr<IUIAutomationSelectionItemPattern> selection;
	element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&selection));
	if (selection != nullptr && SUCCEEDED(selection->Select())) return true;
	ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
	element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(&legacy));
	return legacy != nullptr && SUCCEEDED(legacy->DoDefaultAction());
}

bool chooseIn(IUIAutomation* uia, HWND window, const QList<int>& path) {
	DWORD pid = 0;
	GetWindowThreadProcessId(window, &pid);
	auto* level = window;
	for (qsizetype step = 0; step < path.size(); step++) {
		auto items = itemsOf(uia, level);
		const auto index = path.at(step);
		if (index < 0 || std::cmp_greater_equal(index, items.size())) {
			qCInfo(logOwnMenu) << "Menu entry" << path << "is gone";
			return false;
		}
		auto* element = items.at(static_cast<size_t>(index)).Get();
		if (step + 1 < path.size()) {
			level = openBranch(element, pid);
			if (level == nullptr) {
				qCInfo(logOwnMenu) << "Submenu at" << path.mid(0, step + 1) << "didn't open";
				return false;
			}
			continue;
		}
		traymenu::releaseOwnMenu();
		const auto pressed = press(element);
		qCDebug(logOwnMenu) << "Pressed" << nameOf(element) << "at" << path << (pressed ? "" : "but it failed");
		return pressed;
	}
	return false;
}

} // namespace

OwnMenuReader* OwnMenuReader::instance() {
	static auto* reader = new OwnMenuReader();
	return reader;
}

OwnMenuReader::OwnMenuReader() {
	this->worker = new QObject();
	this->worker->moveToThread(&this->thread);
	QObject::connect(&this->thread, &QThread::finished, this->worker, &QObject::deleteLater);
	this->thread.setObjectName(QStringLiteral("tray-own-menu"));
	this->thread.start();
}

OwnMenuReader::~OwnMenuReader() {
	this->thread.quit();
	this->thread.wait();
}

void OwnMenuReader::read(HWND window, std::function<void(QList<OwnMenuItem>)> done) {
	QMetaObject::invokeMethod(this->worker, [this, window, done = std::move(done)]() mutable {
		DWORD pid = 0;
		GetWindowThreadProcessId(window, &pid);
		QElapsedTimer clock;
		clock.start();
		auto items = readLevel(automation(), window, pid, 0);
		qCDebug(logOwnMenu) << "Read" << items.size() << "entries in" << clock.elapsed() << "ms";
		QMetaObject::invokeMethod(this, [items = std::move(items), done = std::move(done)]() { done(items); });
	});
}

void OwnMenuReader::choose(HWND window, const QList<int>& path, std::function<void(bool)> done) {
	QMetaObject::invokeMethod(this->worker, [this, window, path, done = std::move(done)]() mutable {
		const auto ok = chooseIn(automation(), window, path);
		QMetaObject::invokeMethod(this, [ok, done = std::move(done)]() { done(ok); });
	});
}

} // namespace qs::windows::services::systray
