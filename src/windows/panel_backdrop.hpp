#pragma once

#include <memory>

#include <qmetaobject.h>
#include <qlist.h>
#include <qpointer.h>
#include <qrect.h>
#include <qregion.h>
#include <qquickwindow.h>
#include <qstring.h>
#include <qt_windows.h>

class QObject;

namespace qs::windows {

// Hyprland's blur behind a layer, drawn into the panel's own frame: under what the panel drew, wherever it is more
// opaque than the dot's ignore_alpha (or everywhere, without one), the window manager's picture of the blurred
// wallpaper. Being part of the panel's frame, it has the panel's exact shape and follows its animations.
//
// The dot asks for it with hl.layer_rule (blur, ignore_alpha), which the window manager hands over. What lies behind
// is the wallpaper only: Hyprland's layers also show the windows behind them, which is still missing.
// Off with QS_WINDOWS_PANEL_BLUR=0.
class PanelBackdrop {
public:
	PanelBackdrop();
	~PanelBackdrop();
	PanelBackdrop(const PanelBackdrop&) = delete;
	PanelBackdrop& operator=(const PanelBackdrop&) = delete;
	PanelBackdrop(PanelBackdrop&&) = delete;
	PanelBackdrop& operator=(PanelBackdrop&&) = delete;

	// The panel's window, once it has its native window. Again whenever either changes.
	void attach(QQuickWindow* window, HWND hwnd);
	void release();
	void setNamespace(const QString& ns);
	// Where the panel takes the pointer, in its own coordinates: about where it draws. Without a mask, all of it.
	void setInputMask(const QRegion& region, bool hasMask);

	struct State;

private:
	void refresh(bool redraw);
	// Tells the window manager which parts of the screen the panel's blur covers, so that it makes what lies
	// behind them.
	void sendZones(bool on);

	std::unique_ptr<QObject> context;
	std::unique_ptr<QObject> windowContext;
	QPointer<QQuickWindow> window;
	HWND hwnd = nullptr;
	QString ns;
	QRegion mask;
	bool hasMask = false;
	HWND zonesFor = nullptr;
	QList<QRect> zonesSent;
	std::shared_ptr<State> state;
};

} // namespace qs::windows
