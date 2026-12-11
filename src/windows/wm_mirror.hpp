#pragma once

#include <optional>

#include <qcbormap.h>
#include <qregularexpression.h>
#include <qhash.h>
#include <qlist.h>
#include <qobject.h>
#include <qproperty.h>
#include <qrect.h>
#include <qscreen.h>
#include <qset.h>
#include <qstring.h>
#include <qt_windows.h>
#include <qtclasshelpermacros.h>
#include <qtmetamacros.h>
#include <qtypes.h>
#include <qvariant.h>

namespace riceport::state {
class Client;
}

namespace qs::windows {

class WmMirror;

class MirrorWindow: public QObject {
	Q_OBJECT;

public:
	[[nodiscard]] HWND hwnd() const { return this->mHwnd; }
	[[nodiscard]] quint64 address() const;
	[[nodiscard]] QString addressHex() const;
	[[nodiscard]] MirrorWindow* owner() const;

	[[nodiscard]] QBindable<QString> bindableTitle() { return &this->bTitle; }
	[[nodiscard]] QBindable<QString> bindableAppId() { return &this->bAppId; }
	[[nodiscard]] QBindable<QString> bindableExePath() { return &this->bExePath; }
	[[nodiscard]] QBindable<quint32> bindablePid() { return &this->bPid; }
	[[nodiscard]] QBindable<QScreen*> bindableScreen() { return &this->bScreen; }
	[[nodiscard]] QBindable<QRect> bindableRect() { return &this->bRect; }
	[[nodiscard]] QBindable<bool> bindableMinimized() { return &this->bMinimized; }
	[[nodiscard]] QBindable<bool> bindableMaximized() { return &this->bMaximized; }
	[[nodiscard]] QBindable<bool> bindableFullscreen() { return &this->bFullscreen; }
	[[nodiscard]] QBindable<bool> bindableActivated() { return &this->bActivated; }
	[[nodiscard]] QBindable<qint32> bindableDesktop() { return &this->bDesktop; }

	[[nodiscard]] QString title() const { return this->bTitle.value(); }
	[[nodiscard]] QString appId() const { return this->bAppId.value(); }
	[[nodiscard]] QString exePath() const { return this->bExePath.value(); }
	[[nodiscard]] quint32 pid() const { return this->bPid.value(); }
	[[nodiscard]] QScreen* screen() const { return this->bScreen.value(); }
	[[nodiscard]] QRect rect() const { return this->bRect.value(); }
	[[nodiscard]] bool minimized() const { return this->bMinimized.value(); }
	[[nodiscard]] bool maximized() const { return this->bMaximized.value(); }
	[[nodiscard]] bool fullscreen() const { return this->bFullscreen.value(); }
	[[nodiscard]] bool activated() const { return this->bActivated.value(); }
	[[nodiscard]] qint32 desktop() const { return this->bDesktop.value(); }

	[[nodiscard]] qint32 tiled() const { return this->mTiled; }
	[[nodiscard]] QRect overviewTileRect() const { return this->mOverview; }
	[[nodiscard]] bool special() const { return this->mSpecial; }

	void activate(bool followDesktop = true);
	void close();
	void setMinimized(bool minimized);
	void setMaximized(bool maximized);
	void setFullscreen(bool fullscreen);
	void fullscreenOn(QScreen* screen);

signals:
	void titleChanged();
	void appIdChanged();
	void exePathChanged();
	void pidChanged();
	void screenChanged();
	void rectChanged();
	void minimizedChanged();
	void maximizedChanged();
	void fullscreenChanged();
	void activatedChanged();
	void desktopChanged();

private:
	friend class WmMirror;
	MirrorWindow(WmMirror* mirror, HWND hwnd);

	void apply(const QCborMap& fields);
	void command(const QString& op, const QCborValue& value = {});

	WmMirror* mirror;
	HWND mHwnd;
	qint32 mTiled = -1;
	QRect mOverview;
	bool mSpecial = false;

	// clang-format off
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, QString, bTitle, &MirrorWindow::titleChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, QString, bAppId, &MirrorWindow::appIdChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, QString, bExePath, &MirrorWindow::exePathChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, quint32, bPid, &MirrorWindow::pidChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, QScreen*, bScreen, &MirrorWindow::screenChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, QRect, bRect, &MirrorWindow::rectChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, bool, bMinimized, &MirrorWindow::minimizedChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, bool, bMaximized, &MirrorWindow::maximizedChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, bool, bFullscreen, &MirrorWindow::fullscreenChanged);
	Q_OBJECT_BINDABLE_PROPERTY(MirrorWindow, bool, bActivated, &MirrorWindow::activatedChanged);
	Q_OBJECT_BINDABLE_PROPERTY_WITH_ARGS(MirrorWindow, qint32, bDesktop, -1, &MirrorWindow::desktopChanged);
	// clang-format on
};

class WmMirror: public QObject {
	Q_OBJECT;

public:
	struct Desktop {
		QString id;
		QString name;
		bool operator==(const Desktop&) const = default;
	};

	static WmMirror* instance();

	[[nodiscard]] const QList<MirrorWindow*>& windows() const { return this->mWindows; }
	[[nodiscard]] MirrorWindow* activeWindow() const { return this->mActive; }
	[[nodiscard]] MirrorWindow* windowFor(HWND hwnd) const { return this->byHwnd.value(hwnd); }
	[[nodiscard]] qsizetype shownDesktop() const { return this->mShown; }
	[[nodiscard]] bool specialShown() const { return this->mSpecialShown; }
	[[nodiscard]] HMONITOR specialMonitor() const { return this->mSpecialMonitor; }
	[[nodiscard]] const QList<Desktop>& desktops() const { return this->mDesktops; }
	[[nodiscard]] qsizetype currentDesktop() const { return this->mCurrentDesktop; }
	[[nodiscard]] bool desktopAccessorLoaded() const { return this->mDesktopAccessor; }
	[[nodiscard]] bool isWindowOnCurrentDesktop(HWND hwnd);
	[[nodiscard]] bool isWindowPinned(HWND hwnd);
	bool pinWindow(HWND hwnd, bool pinned);
	void moveWindowToDesktop(HWND hwnd, qsizetype index);
	void loadHyprlandConfig();
	[[nodiscard]] bool hyprlandConfigRequested() const { return this->mHyprConfigRequested; }
	[[nodiscard]] bool hyprlandBindsKnown() const { return this->mBindsKnown; }
	[[nodiscard]] bool hyprlandConfigLoaded() const { return this->mHyprConfigLoaded; }
	[[nodiscard]] bool hyprlandBindsOwnedByWm() const { return this->mBindsOwnedByWm; }
	[[nodiscard]] const QString& hyprlandConfigPath() const { return this->mHyprConfigPath; }
	[[nodiscard]] const QList<QCborMap>& hyprlandBinds() const { return this->mBinds; }
	void invokeLua(int function);

	// What the dot's hl.layer_rule calls ask of a layer (a panel) with this namespace, the later rules winning.
	struct LayerRule {
		bool blur = false;
		// The blur only where the panel is more opaque than this (Hyprland's ignore_alpha).
		std::optional<double> ignoreAlpha;
	};
	[[nodiscard]] LayerRule layerRule(const QString& ns) const;
	// A picture of a monitor's blurred wallpaper the window manager shares.
	struct WallpaperBlur {
		QRect monitor;
		quintptr handle = 0;
		qint64 painted = 0;
		bool operator==(const WallpaperBlur&) const = default;
	};
	[[nodiscard]] const QList<WallpaperBlur>& wallpaperBlur() const { return this->mWallpaperBlur; }

	void send(const QCborMap& command);
	void workAreaChanged(bool evenWhenTilingOff);
	void setSuperDragSuspended(bool suspended);
	void setTaskbarHidden(bool hidden);
	void setPanelReservation(HWND hwnd, const QRect& monitor, UINT edge, const QRect& reserved);
	void clearPanelReservation(HWND hwnd);
	void enableWorkspaceWheel();
	void panelAdded(const QCborMap& panel);
	void panelRemoved(qint64 id);
	void panelForgotten(qint64 id);
	void stackPanel(const QCborMap& panel);
	void setFullscreenAppActive(bool active);
	void watchSettings(const QString& group);
	[[nodiscard]] QVariant setting(const QString& key) const { return this->settings.value(key); }
	void relayout();
	void mouseHookInstalled();
	void dispatch(const QString& request);
	[[nodiscard]] QByteArray hyprQuery(const QCborMap& request);
	void expectBarSpace(const QString& screenName, bool top, int reserved);
	void setTouchpadFingers(bool four, bool three);
	void simulateSwipe(double distance, int durationMs);

signals:
	void windowAdded(MirrorWindow* window);
	void windowRemoved(MirrorWindow* window);
	void activeWindowChanged();
	void flushed();
	void moveSizeStarted(MirrorWindow* window);
	void moveSizeEnded(MirrorWindow* window);
	void foregroundChanged(HWND hwnd, quint32 time);
	void shownChanged();
	void desktopsChanged();
	void currentDesktopChanged();
	void desktopAccessorReady();
	void hyprlandBindsChanged();
	void specialShownChanged();
	void specialMembershipChanged();
	void windowTilingChanged(MirrorWindow* window);
	void layoutApplied();
	void panelLayerRequested(qint64 id);
	void settingChanged(const QString& key);
	void verticalSwiped();
	void pinched();
	void layerRulesChanged();
	void wallpaperBlurChanged();

private:
	WmMirror();
	Q_DISABLE_COPY_MOVE(WmMirror);

	void apply(const QCborMap& message);
	void remember(const QCborMap& command);
	void reconnected();
	[[nodiscard]] MirrorWindow* windowAt(const QCborValue& address) const;
	void dropWindow(HWND hwnd);

	QList<MirrorWindow*> mWindows;
	QHash<HWND, MirrorWindow*> byHwnd;
	MirrorWindow* mActive = nullptr;
	qsizetype mShown = -1;
	QList<Desktop> mDesktops;
	qsizetype mCurrentDesktop = -1;
	bool mDesktopAccessor = false;
	bool mHyprConfigRequested = false;
	bool mBindsKnown = false;
	bool mHyprConfigLoaded = false;
	bool mBindsOwnedByWm = false;
	QString mHyprConfigPath;
	QList<QCborMap> mBinds;
	struct StoredLayerRule {
		QRegularExpression regex;
		bool negative = false;
		std::optional<bool> blur;
		std::optional<double> ignoreAlpha;
	};
	QList<StoredLayerRule> mLayerRules;
	QList<WallpaperBlur> mWallpaperBlur;
	bool mSpecialShown = false;
	HMONITOR mSpecialMonitor = nullptr;
	QHash<QString, QVariant> settings;
	riceport::state::Client* channel = nullptr;
	bool everConnected = false;
	QSet<HWND> stale;
	QHash<QString, QCborMap> standing;
	QList<QString> standingOrder;
};

} // namespace qs::windows
