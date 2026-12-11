#include "partial_present.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <dxgi1_3.h>
#include <private/qquickwindow_p.h>
#include <private/qrhid3d11_p.h>
#include <private/qsgbatchrenderer_p.h>
#include <qcolor.h>
#include <qelapsedtimer.h>
#include <qlogging.h>
#include <qloggingcategory.h>
#include <qmatrix4x4.h>
#include <qobject.h>
#include <qquickwindow.h>
#include <qrect.h>
#include <qregion.h>
#include <qsgmaterial.h>
#include <qsgnode.h>
#include <qsgrendernode.h>
#include <qtenvironmentvariables.h>
#include <wrl/client.h>

#include "../core/logcat.hpp"

namespace qs::windows {

namespace {

QS_LOGGING_CATEGORY(logPartial, "quickshell.windows.partial", QtInfoMsg);

using Microsoft::WRL::ComPtr;

// Antialiased edges are moved by the vertex shader, past the geometry.
constexpr int EDGE = 2;
// More pieces than this are sent as the box around them.
constexpr int MAX_PIECES = 8;
// A whole frame goes out once in a while, so that a mistake cannot stay on screen.
constexpr int WHOLE_EVERY_MS = 2000;
constexpr size_t PRESENT_SLOT = 8;
constexpr size_t CREATE_FOR_COMPOSITION_SLOT = 24;

bool gInstalled = false;
bool gCheck = false;
// Declares almost nothing, to see that the comparison notices.
bool gLie = false;

class PartialRenderer: public QSGBatchRenderer::Renderer {
public:
	using QSGBatchRenderer::Renderer::Renderer;

	void renderScene() override {
		QSGBatchRenderer::Renderer::renderScene();
		if (this->tracking) this->resolve();
	}

	// What changed since the last time, in the window's pixels. Nothing is noted until the first call, and that one
	// gives the whole window.
	QRegion takeDamage() {
		if (!this->tracking) {
			this->tracking = true;
			this->whole = true;
			return this->viewportRect();
		}
		return std::exchange(this->damage, {});
	}

protected:
	void nodeChanged(QSGNode* node, QSGNode::DirtyState state) override {
		if (this->tracking) this->note(node, state);
		QSGBatchRenderer::Renderer::nodeChanged(node, state);
	}

private:
	// Where a node's vertices reach, unless its shader moves them anywhere.
	struct Bounds {
		QRectF rect;
		bool isInfinite = false;
	};
	struct Place {
		Bounds local;
		QRect shown;
		bool known = false;
	};
	struct Around {
		QMatrix4x4 matrix;
		QRectF clip;
		bool hidden = false;
	};

	static Bounds boundsOf(QSGGeometryNode* node) {
		const auto* geometry = node->geometry();
		if (geometry == nullptr || geometry->vertexCount() == 0) return {};
		const auto& position = geometry->attributes()[0];
		if (position.type != QSGGeometry::FloatType || position.tupleSize < 2) return {.isInfinite = true};
		const auto* material = node->activeMaterial();
		if (material != nullptr && std::strstr(typeid(*material).name(), "Particle") != nullptr) return {.isInfinite = true};
		const auto* vertex = static_cast<const char*>(geometry->vertexData());
		float box[4] {INFINITY, INFINITY, -INFINITY, -INFINITY};
		for (auto i = 0; i < geometry->vertexCount(); ++i, vertex += geometry->sizeOfVertex()) {
			float at[2];
			std::memcpy(at, vertex, sizeof(at));
			box[0] = std::min(box[0], at[0]);
			box[1] = std::min(box[1], at[1]);
			box[2] = std::max(box[2], at[0]);
			box[3] = std::max(box[3], at[1]);
		}
		if (!std::isfinite(box[0] + box[1] + box[2] + box[3])) return {.isInfinite = true};
		return {.rect = QRectF(QPointF(box[0], box[1]), QPointF(box[2], box[3]))};
	}

	void note(QSGNode* node, QSGNode::DirtyState state) {
		if (state & QSGNode::DirtyNodeRemoved) {
			this->forget(node);
			return;
		}
		if (this->whole) return;
		constexpr auto below = QSGNode::DirtyMatrix | QSGNode::DirtyNodeAdded | QSGNode::DirtyOpacity
		                     | QSGNode::DirtyForceUpdate | QSGNode::DirtySubtreeBlocked;
		if (state & QSGNode::DirtyGeometry) {
			if (auto found = this->places.find(node); found != this->places.end()) found->second.known = false;
		}
		const auto clips = node->type() == QSGNode::ClipNodeType && (state & QSGNode::DirtyGeometry);
		if ((state & below) || clips) this->branches.insert(node);
		else if (state & (QSGNode::DirtyGeometry | QSGNode::DirtyMaterial)) this->single.insert(node);
	}

	void forget(QSGNode* node) {
		this->branches.erase(node);
		this->single.erase(node);
		if (auto found = this->places.find(node); found != this->places.end()) {
			this->damage += found->second.shown;
			this->places.erase(found);
		}
		for (auto* child = node->firstChild(); child != nullptr; child = child->nextSibling()) this->forget(child);
	}

	void resolve() {
		const auto viewport = this->viewportRect();
		const auto projection = this->projectionMatrix(0);
		if (viewport != this->lastViewport || projection != this->lastProjection || this->clearColor() != this->lastClear) {
			this->whole = true;
			this->lastViewport = viewport;
			this->lastProjection = projection;
			this->lastClear = this->clearColor();
		}
		if (this->rootNode() == nullptr) return;
		if (std::exchange(this->whole, false)) {
			this->places.clear();
			this->walk(this->rootNode(), this->outside());
			this->damage = viewport;
		} else {
			for (auto* node: this->branches) {
				auto inside = false;
				for (auto* above = node->parent(); above != nullptr && !inside; above = above->parent())
					inside = this->branches.contains(above);
				if (!inside) this->walk(node, this->around(node));
			}
			for (auto* node: this->single) this->look(node, this->around(node));
			this->damage &= viewport;
		}
		this->branches.clear();
		this->single.clear();
	}

	[[nodiscard]] Around outside() const { return {.matrix = this->lastProjection, .clip = this->lastViewport, .hidden = false}; }

	[[nodiscard]] QRectF toPixels(const QMatrix4x4& matrix, const QRectF& rect) const {
		const auto ndc = matrix.mapRect(rect);
		const auto width = this->lastViewport.width() / 2.0;
		const auto height = this->lastViewport.height() / 2.0;
		return {
		    this->lastViewport.x() + (ndc.x() + 1) * width,
		    this->lastViewport.y() + (1 - ndc.bottom()) * height,
		    ndc.width() * width,
		    ndc.height() * height,
		};
	}

	void enter(QSGNode* node, Around& around) const {
		if (node->isSubtreeBlocked()) around.hidden = true;
		if (node->type() == QSGNode::TransformNodeType) {
			around.matrix *= static_cast<QSGTransformNode*>(node)->matrix(); // NOLINT
		} else if (node->type() == QSGNode::ClipNodeType) {
			auto* clip = static_cast<QSGClipNode*>(node); // NOLINT
			if (clip->isRectangular()) around.clip &= this->toPixels(around.matrix, clip->clipRect());
		}
	}

	// What the nodes above this one do to it.
	[[nodiscard]] Around around(QSGNode* node) const {
		std::vector<QSGNode*> above;
		for (auto* parent = node->parent(); parent != nullptr; parent = parent->parent()) above.push_back(parent);
		auto result = this->outside();
		for (auto i = above.rbegin(); i != above.rend(); ++i) this->enter(*i, result);
		return result;
	}

	void walk(QSGNode* node, Around around) {
		this->look(node, around);
		this->enter(node, around);
		for (auto* child = node->firstChild(); child != nullptr; child = child->nextSibling()) this->walk(child, around);
	}

	// Both where the node was and where it is now have changed.
	void look(QSGNode* node, const Around& around) {
		QRect shown;
		if (node->type() == QSGNode::RenderNodeType) {
			this->damage = this->lastViewport;
			return;
		}
		if (node->type() != QSGNode::GeometryNodeType) return;
		auto& place = this->places[node];
		if (!place.known) {
			place.local = boundsOf(static_cast<QSGGeometryNode*>(node)); // NOLINT
			place.known = true;
		}
		if (place.local.isInfinite) shown = this->lastViewport;
		else if (!around.hidden && !node->isSubtreeBlocked() && !place.local.rect.isEmpty())
			shown = (this->toPixels(around.matrix, place.local.rect).toAlignedRect().adjusted(-EDGE, -EDGE, EDGE, EDGE)) & around.clip.toAlignedRect();
		this->damage += place.shown;
		this->damage += shown;
		place.shown = shown;
	}

	std::unordered_map<QSGNode*, Place> places;
	std::unordered_set<QSGNode*> branches;
	std::unordered_set<QSGNode*> single;
	QRegion damage;
	QRect lastViewport;
	QMatrix4x4 lastProjection;
	QColor lastClear;
	bool tracking = false;
	bool whole = false;
};

// Swap chains whose next present sends only a part. Windows of different threads come here at once.
struct Chain {
	QRegion damage;
	QSize size;
	bool ready = false;
	bool presented = false;
	QElapsedTimer sinceWhole;
	int frames = 0;
	int wholes = 0;
	// Presents that did not answer S_OK, and the last answer: for the log.
	int refused = 0;
	HRESULT lastAnswer = S_OK;
	double share = 0;
	std::vector<quint32> before;
};
std::mutex gMutex;
std::unordered_map<IDXGISwapChain*, Chain> gChains;
std::unordered_map<void**, void*> gPresents;

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using CreateFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
CreateFn gCreate = nullptr;

void* replaceSlot(void** table, size_t slot, void* with) {
	DWORD old = 0;
	if (!VirtualProtect(&table[slot], sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
	auto* before = std::exchange(table[slot], with);
	VirtualProtect(&table[slot], sizeof(void*), old, &old);
	return before;
}

// Compares the frame about to go out with the one before it.
void check(IDXGISwapChain* chain, Chain& state, const QRegion& declared) {
	ComPtr<ID3D11Texture2D> picture;
	ComPtr<ID3D11Texture2D> copy;
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(picture.GetAddressOf())))) return;
	D3D11_TEXTURE2D_DESC description {};
	picture->GetDesc(&description);
	picture->GetDevice(device.GetAddressOf());
	device->GetImmediateContext(context.GetAddressOf());
	description.Usage = D3D11_USAGE_STAGING;
	description.BindFlags = 0;
	description.MiscFlags = 0;
	description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	if (FAILED(device->CreateTexture2D(&description, nullptr, copy.GetAddressOf()))) return;
	context->CopyResource(copy.Get(), picture.Get());
	D3D11_MAPPED_SUBRESOURCE map {};
	if (FAILED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
	const auto width = static_cast<int>(description.Width);
	const auto height = static_cast<int>(description.Height);
	std::vector<quint32> now(static_cast<size_t>(width) * height);
	for (auto y = 0; y < height; ++y)
		std::memcpy(&now[static_cast<size_t>(y) * width], static_cast<const char*>(map.pData) + static_cast<size_t>(y) * map.RowPitch, static_cast<size_t>(width) * 4);
	context->Unmap(copy.Get(), 0);
	if (state.before.size() == now.size()) {
		const auto outside = QRegion(0, 0, width, height) - declared;
		QRect wrong;
		auto count = 0;
		for (const auto& rect: outside)
			for (auto y = rect.top(); y <= rect.bottom(); ++y)
				for (auto x = rect.left(); x <= rect.right(); ++x) {
					const auto at = static_cast<size_t>(y) * width + x;
					if (now[at] == state.before[at]) continue;
					wrong |= QRect(x, y, 1, 1);
					++count;
				}
		if (count > 0)
			qCWarning(logPartial) << "Changed outside the declared part:" << count << "pixels in" << wrong << "declared" << declared.boundingRect();
	}
	state.before = std::move(now);
}

HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* chain, UINT interval, UINT flags) {
	PresentFn original = nullptr;
	DXGI_PRESENT_PARAMETERS parameters {};
	RECT pieces[MAX_PIECES];
	{
		auto lock = std::lock_guard(gMutex);
		original = reinterpret_cast<PresentFn>(gPresents[*reinterpret_cast<void***>(chain)]);
		auto found = gChains.find(chain);
		if (found != gChains.end() && found->second.ready && flags == 0) {
			auto& state = found->second;
			auto region = std::exchange(state.damage, {});
			state.ready = false;
			const auto screen = QRect(QPoint(), state.size);
			const auto whole = !state.presented || !state.sinceWhole.isValid() || state.sinceWhole.elapsed() > WHOLE_EVERY_MS;
			if (whole) region = screen;
			// Nothing to see: one pixel keeps the pace of the window's frames.
			if (region.isEmpty()) region = QRect(0, 0, 1, 1);
			if (region.rectCount() > MAX_PIECES) region = region.boundingRect();
			if (gLie) region = QRect(0, 0, 1, 1);
			if (gCheck) check(chain, state, region);
			auto area = 0.0;
			for (const auto& rect: region) area += static_cast<double>(rect.width()) * rect.height();
			const auto share = area / std::max(1.0, static_cast<double>(screen.width()) * screen.height());
			if (share < 0.9) {
				for (const auto& rect: region) pieces[parameters.DirtyRectsCount++] = {rect.left(), rect.top(), rect.right() + 1, rect.bottom() + 1};
				parameters.pDirtyRects = pieces;
			} else {
				state.sinceWhole.start();
				++state.wholes;
			}
			state.share += share;
			if (++state.frames == 200) {
				qCInfo(logPartial) << "Window" << state.size << "200 frames," << state.wholes << "whole, sent on average" << state.share / 2 << "%," << state.refused << "not S_OK, last" << Qt::hex << state.lastAnswer;
				state.frames = state.wholes = state.refused = 0;
				state.share = 0;
			}
		}
	}
	if (parameters.DirtyRectsCount == 0) {
		const auto result = original(chain, interval, flags);
		auto lock = std::lock_guard(gMutex);
		if (auto found = gChains.find(chain); found != gChains.end()) {
		found->second.presented = result == S_OK;
		if (result != S_OK) {
			++found->second.refused;
			found->second.lastAnswer = result;
		}
	}
		return result;
	}
	ComPtr<IDXGISwapChain1> chain1;
	auto result = chain->QueryInterface(IID_PPV_ARGS(chain1.GetAddressOf()));
	if (SUCCEEDED(result)) result = chain1->Present1(interval, flags, &parameters);
	if (result == DXGI_ERROR_INVALID_CALL || result == E_NOINTERFACE) {
		qCWarning(logPartial) << "Windows refused a part of a frame; it goes whole" << Qt::hex << result;
		result = original(chain, interval, flags);
	}
	auto lock = std::lock_guard(gMutex);
	if (auto found = gChains.find(chain); found != gChains.end()) {
		found->second.presented = result == S_OK;
		if (result != S_OK) {
			++found->second.refused;
			found->second.lastAnswer = result;
		}
	}
	return result;
}

// A chain that discards its pictures cannot take a part of one.
HRESULT STDMETHODCALLTYPE createForComposition(IDXGIFactory2* factory, IUnknown* device, const DXGI_SWAP_CHAIN_DESC1* wanted,
                                               IDXGIOutput* output, IDXGISwapChain1** chain) {
	auto description = *wanted;
	if (description.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD) description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
	const auto result = gCreate(factory, device, &description, output, chain);
	if (FAILED(result) || chain == nullptr || *chain == nullptr) return result;
	auto lock = std::lock_guard(gMutex);
	// The address may have been another chain's.
	gChains.erase(*chain);
	auto** table = *reinterpret_cast<void***>(*chain);
	if (!gPresents.contains(table)) {
		gPresents[table] = table[PRESENT_SLOT];
		if (replaceSlot(table, PRESENT_SLOT, reinterpret_cast<void*>(&present)) == nullptr) gPresents.erase(table);
	}
	return result;
}

void frameRecorded(QQuickWindow* window) {
	auto* renderer = dynamic_cast<PartialRenderer*>(QQuickWindowPrivate::get(window)->renderer);
	auto* access = window->rendererInterface();
	if (renderer == nullptr || access == nullptr || access->graphicsApi() != QSGRendererInterface::Direct3D11) return;
	auto* chain = static_cast<QRhiSwapChain*>(access->getResource(window, QSGRendererInterface::RhiSwapchainResource));
	if (chain == nullptr) return;
	auto* dxgi = static_cast<QD3D11SwapChain*>(chain)->swapChain; // NOLINT
	if (dxgi == nullptr) return;
	const auto damage = renderer->takeDamage();
	auto lock = std::lock_guard(gMutex);
	if (!gPresents.contains(*reinterpret_cast<void***>(dxgi))) return;
	auto& state = gChains[dxgi];
	const auto size = chain->currentPixelSize();
	if (state.size != size) {
		state.size = size;
		state.presented = false;
	}
	// A frame that never went out leaves its part for the next.
	state.damage += damage;
	state.ready = true;
}

} // namespace

QSGRenderer* PartialRenderContext::createRenderer(QSGRendererInterface::RenderMode mode) {
	if (!gInstalled) return QSGDefaultRenderContext::createRenderer(mode);
	return new PartialRenderer(this, mode);
}

void installPartialPresent() {
	if (qEnvironmentVariable("QS_WINDOWS_PARTIAL_PRESENT") == "0") return;
	ComPtr<IDXGIFactory2> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return;
	auto** table = *reinterpret_cast<void***>(factory.Get());
	gCreate = reinterpret_cast<CreateFn>(table[CREATE_FOR_COMPOSITION_SLOT]);
	gInstalled = replaceSlot(table, CREATE_FOR_COMPOSITION_SLOT, reinterpret_cast<void*>(&createForComposition)) != nullptr;
	gCheck = qEnvironmentVariableIntValue("QS_WINDOWS_PARTIAL_PRESENT_CHECK") >= 1;
	gLie = qEnvironmentVariableIntValue("QS_WINDOWS_PARTIAL_PRESENT_CHECK") == 2;
	qCInfo(logPartial) << "Windows get only the changed part of each frame:" << gInstalled << "checked:" << gCheck;
}

void presentWholeNext(QQuickWindow* window) {
	auto* access = window == nullptr ? nullptr : window->rendererInterface();
	if (!gInstalled || access == nullptr || access->graphicsApi() != QSGRendererInterface::Direct3D11) return;
	auto* chain = static_cast<QRhiSwapChain*>(access->getResource(window, QSGRendererInterface::RhiSwapchainResource));
	auto* dxgi = chain == nullptr ? nullptr : static_cast<QD3D11SwapChain*>(chain)->swapChain; // NOLINT
	if (dxgi == nullptr) return;
	auto lock = std::lock_guard(gMutex);
	if (auto found = gChains.find(dxgi); found != gChains.end()) found->second.presented = false;
}

void presentPartially(QQuickWindow* window) {
	if (!gInstalled || window == nullptr) return;
	// On the window's render thread, between drawing the frame and presenting it.
	QObject::connect(window, &QQuickWindow::afterRendering, window, [window] { frameRecorded(window); },
	                 static_cast<Qt::ConnectionType>(Qt::DirectConnection));
}

} // namespace qs::windows
