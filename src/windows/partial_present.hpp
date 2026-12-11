#pragma once

#include <private/qsgdefaultrendercontext_p.h>
#include <private/qsgrenderer_p.h>
#include <qsgrendererinterface.h>

class QQuickWindow;

namespace qs::windows {

// Qt presents whole windows, and for a see-through panel the size of the screen DWM then blends the whole
// screen again, although only an indicator moved in it. This tells Windows which part of a frame changed.
//
// The renderer of each window notes what its scene graph changes; the present sends the old and the new place of
// those nodes. Off with QS_WINDOWS_PARTIAL_PRESENT=0. With QS_WINDOWS_PARTIAL_PRESENT_CHECK=1 every frame
// is compared with the one before, and anything that changed outside the declared part is logged; 2 declares a
// wrong part on purpose, to try the comparison itself.

class PartialRenderContext: public QSGDefaultRenderContext {
public:
	explicit PartialRenderContext(QSGContext* context): QSGDefaultRenderContext(context) {}
	QSGRenderer* createRenderer(QSGRendererInterface::RenderMode mode) override;
};

// Before any window is shown.
void installPartialPresent();
void presentPartially(QQuickWindow* window);
// On the window's render thread: its next present goes out whole, as something changed all over it.
void presentWholeNext(QQuickWindow* window);

} // namespace qs::windows
