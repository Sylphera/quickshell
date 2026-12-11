#include "panel_backdrop.hpp"

#include <cstring>
#include <mutex>
#include <utility>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <private/qrhid3d11_p.h>
#include <qcborarray.h>
#include <qcbormap.h>
#include <qlogging.h>
#include <qloggingcategory.h>
#include <qobject.h>
#include <qquickwindow.h>
#include <qrect.h>
#include <qsgrendererinterface.h>
#include <qtenvironmentvariables.h>
#include <wrl/client.h>

#include "../core/logcat.hpp"
#include "partial_present.hpp"
#include "wm_mirror.hpp"

namespace qs::windows {

namespace {

QS_LOGGING_CATEGORY(logBackdrop, "quickshell.windows.backdrop", QtInfoMsg);

using Microsoft::WRL::ComPtr;

// The panel's own pixels stay as they are; under them, where the panel is opaque enough, the blurred wallpaper.
// Its pixels are premultiplied, and so are the wallpaper's, which is opaque.
constexpr char SHADER[] = R"(
Texture2D drawn : register(t0);
Texture2D wallpaper : register(t1);
SamplerState smooth : register(s0);
cbuffer Place : register(b0) {
	float2 origin;
	float2 size;
	float threshold;
	float3 unused;
};

float4 vs(uint id : SV_VertexID) : SV_Position {
	float2 corner = float2((id << 1) & 2, id & 2);
	return float4(corner * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 ps(float4 position : SV_Position) : SV_Target {
	float4 panel = drawn.Load(int3(position.xy, 0));
	if (panel.a <= threshold) return panel;
	float4 behind = wallpaper.SampleLevel(smooth, (position.xy + origin) / size, 0);
	return panel + behind * (1 - panel.a);
}
)";

struct Place {
	float origin[2];
	float size[2];
	float threshold;
	float unused[3];
};

bool enabled() {
	static const auto on = qEnvironmentVariable("QS_WINDOWS_PANEL_BLUR") != QStringLiteral("0");
	return on;
}

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
	ComPtr<ID3DBlob> code;
	ComPtr<ID3DBlob> errors;
	if (FAILED(D3DCompile(SHADER, sizeof(SHADER) - 1, "panel_backdrop", nullptr, nullptr, entry, target,
	                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.GetAddressOf(), errors.GetAddressOf())))
	{
		qCWarning(logBackdrop).noquote() << "The panel blur shader does not compile:"
		                                 << (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
		return nullptr;
	}
	return code;
}

} // namespace

struct PanelBackdrop::State {
	// Set on the main thread, read on the render thread.
	struct Wanted {
		bool on = false;
		float threshold = -1;
		quintptr picture = 0;
		qint64 painted = 0;
		QRect monitor;
		HWND hwnd = nullptr;
		bool operator==(const Wanted&) const = default;
	};
	std::mutex mutex;
	Wanted wanted;

	// The render thread's own.
	struct Drawn {
		Wanted wanted;
		QPoint origin;
		bool operator==(const Drawn&) const = default;
	};
	Drawn drawn;
	ID3D11Device* device = nullptr;
	ComPtr<ID3D11VertexShader> vertex;
	ComPtr<ID3D11PixelShader> pixel;
	ComPtr<ID3D11SamplerState> sampler;
	ComPtr<ID3D11RasterizerState> raster;
	ComPtr<ID3D11Buffer> place;
	ComPtr<ID3D11Texture2D> copy;
	ComPtr<ID3D11ShaderResourceView> copyView;
	ID3D11Texture2D* target = nullptr;
	ComPtr<ID3D11RenderTargetView> targetView;
	quintptr opened = 0;
	ComPtr<ID3D11ShaderResourceView> wallpaper;
	bool failed = false;
	bool refusedPicture = false;

	void render(QQuickWindow* window);
	bool prepare(ID3D11Device* d3d);
	bool openPicture(quintptr handle);
	bool copyOf(ID3D11Texture2D* buffer);
};

bool PanelBackdrop::State::prepare(ID3D11Device* d3d) {
	if (d3d == this->device) return !this->failed;
	// A new device: nothing made on the old one is any good.
	this->vertex.Reset();
	this->pixel.Reset();
	this->sampler.Reset();
	this->raster.Reset();
	this->place.Reset();
	this->copy.Reset();
	this->copyView.Reset();
	this->target = nullptr;
	this->targetView.Reset();
	this->opened = 0;
	this->wallpaper.Reset();
	this->refusedPicture = false;
	this->device = d3d;
	const auto vertexCode = compile("vs", "vs_5_0");
	const auto pixelCode = compile("ps", "ps_5_0");
	D3D11_SAMPLER_DESC sampling {};
	sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampling.MaxLOD = D3D11_FLOAT32_MAX;
	D3D11_RASTERIZER_DESC rasterizing {};
	rasterizing.FillMode = D3D11_FILL_SOLID;
	rasterizing.CullMode = D3D11_CULL_NONE;
	rasterizing.DepthClipEnable = TRUE;
	D3D11_BUFFER_DESC buffer {};
	buffer.ByteWidth = sizeof(Place);
	buffer.Usage = D3D11_USAGE_DEFAULT;
	buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	this->failed = vertexCode == nullptr || pixelCode == nullptr
	            || FAILED(d3d->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr,
	                                              this->vertex.GetAddressOf()))
	            || FAILED(d3d->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr,
	                                             this->pixel.GetAddressOf()))
	            || FAILED(d3d->CreateSamplerState(&sampling, this->sampler.GetAddressOf()))
	            || FAILED(d3d->CreateRasterizerState(&rasterizing, this->raster.GetAddressOf()))
	            || FAILED(d3d->CreateBuffer(&buffer, nullptr, this->place.GetAddressOf()));
	if (this->failed) qCWarning(logBackdrop) << "The panel blur cannot be drawn on this device";
	return !this->failed;
}

bool PanelBackdrop::State::openPicture(quintptr handle) {
	if (handle == this->opened && this->wallpaper != nullptr) return true;
	this->wallpaper.Reset();
	this->opened = handle;
	ComPtr<ID3D11Texture2D> picture;
	if (FAILED(this->device->OpenSharedResource(reinterpret_cast<HANDLE>(handle), IID_PPV_ARGS(picture.GetAddressOf()))) // NOLINT
	    || FAILED(this->device->CreateShaderResourceView(picture.Get(), nullptr, this->wallpaper.GetAddressOf())))
	{
		if (!std::exchange(this->refusedPicture, true))
			qCWarning(logBackdrop) << "The window manager's picture of the wallpaper cannot be opened";
		this->wallpaper.Reset();
		return false;
	}
	return true;
}

bool PanelBackdrop::State::copyOf(ID3D11Texture2D* buffer) {
	D3D11_TEXTURE2D_DESC like {};
	buffer->GetDesc(&like);
	if (like.SampleDesc.Count != 1) return false;
	if (this->copy != nullptr) {
		D3D11_TEXTURE2D_DESC have {};
		this->copy->GetDesc(&have);
		if (have.Width != like.Width || have.Height != like.Height || have.Format != like.Format) {
			this->copy.Reset();
			this->copyView.Reset();
		}
	}
	if (this->copy == nullptr) {
		like.MipLevels = like.ArraySize = 1;
		like.Usage = D3D11_USAGE_DEFAULT;
		like.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		like.CPUAccessFlags = 0;
		like.MiscFlags = 0;
		if (FAILED(this->device->CreateTexture2D(&like, nullptr, this->copy.GetAddressOf()))
		    || FAILED(this->device->CreateShaderResourceView(this->copy.Get(), nullptr, this->copyView.GetAddressOf())))
		{
			this->copy.Reset();
			this->copyView.Reset();
			return false;
		}
	}
	if (buffer != this->target) {
		this->targetView.Reset();
		this->target = buffer;
		if (FAILED(this->device->CreateRenderTargetView(buffer, nullptr, this->targetView.GetAddressOf()))) {
			this->target = nullptr;
			return false;
		}
	}
	return true;
}

// On the window's render thread, after the scene and before the present.
void PanelBackdrop::State::render(QQuickWindow* window) {
	Drawn now;
	{
		auto lock = std::lock_guard(this->mutex);
		now.wanted = this->wanted;
	}
	auto* access = window->rendererInterface();
	if (access == nullptr || access->graphicsApi() != QSGRendererInterface::Direct3D11) return;
	auto on = now.wanted.on && now.wanted.picture != 0 && now.wanted.hwnd != nullptr;
	if (on) {
		POINT client {};
		ClientToScreen(now.wanted.hwnd, &client);
		now.origin = QPoint(client.x, client.y) - now.wanted.monitor.topLeft();
	}
	// What lies outside the part that changed must stay as it was shown: anything else changes it all.
	if (now != this->drawn) {
		this->drawn = now;
		presentWholeNext(window);
	}
	if (!on) return;

	auto* d3d = static_cast<ID3D11Device*>(access->getResource(window, QSGRendererInterface::DeviceResource));
	auto* context = static_cast<ID3D11DeviceContext*>(access->getResource(window, QSGRendererInterface::DeviceContextResource));
	auto* chain = static_cast<QRhiSwapChain*>(access->getResource(window, QSGRendererInterface::RhiSwapchainResource));
	auto* dxgi = chain == nullptr ? nullptr : static_cast<QD3D11SwapChain*>(chain)->swapChain; // NOLINT
	if (d3d == nullptr || context == nullptr || dxgi == nullptr || chain->sampleCount() > 1) return;
	if (!this->prepare(d3d) || !this->openPicture(now.wanted.picture)) return;

	// Whatever Qt still holds back goes first.
	window->beginExternalCommands();
	ComPtr<ID3D11Texture2D> buffer;
	if (SUCCEEDED(dxgi->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf()))) && this->copyOf(buffer.Get())) {
		D3D11_TEXTURE2D_DESC size {};
		buffer->GetDesc(&size);
		context->CopyResource(this->copy.Get(), buffer.Get());
		const Place place {
		    .origin = {static_cast<float>(now.origin.x()), static_cast<float>(now.origin.y())},
		    .size = {static_cast<float>(now.wanted.monitor.width()), static_cast<float>(now.wanted.monitor.height())},
		    .threshold = now.wanted.threshold,
		    .unused = {},
		};
		context->UpdateSubresource(this->place.Get(), 0, nullptr, &place, 0, 0);
		const D3D11_VIEWPORT viewport {0, 0, static_cast<float>(size.Width), static_cast<float>(size.Height), 0, 1};
		ID3D11ShaderResourceView* views[] = {this->copyView.Get(), this->wallpaper.Get()};
		auto* rtv = this->targetView.Get();
		context->OMSetRenderTargets(1, &rtv, nullptr);
		context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
		context->OMSetDepthStencilState(nullptr, 0);
		context->RSSetState(this->raster.Get());
		context->RSSetViewports(1, &viewport);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->VSSetShader(this->vertex.Get(), nullptr, 0);
		context->GSSetShader(nullptr, nullptr, 0);
		context->HSSetShader(nullptr, nullptr, 0);
		context->DSSetShader(nullptr, nullptr, 0);
		context->PSSetShader(this->pixel.Get(), nullptr, 0);
		context->PSSetShaderResources(0, 2, views);
		auto* sampler = this->sampler.Get();
		context->PSSetSamplers(0, 1, &sampler);
		auto* constants = this->place.Get();
		context->PSSetConstantBuffers(0, 1, &constants);
		context->Draw(3, 0);
		ID3D11ShaderResourceView* none[] = {nullptr, nullptr};
		context->PSSetShaderResources(0, 2, none);
	}
	window->endExternalCommands();
}

PanelBackdrop::PanelBackdrop(): context(new QObject()), state(std::make_shared<State>()) {
	if (!enabled()) return;
	auto* mirror = WmMirror::instance();
	QObject::connect(mirror, &WmMirror::layerRulesChanged, this->context.get(), [this] { this->refresh(false); });
	QObject::connect(mirror, &WmMirror::wallpaperBlurChanged, this->context.get(), [this] { this->refresh(true); });
}

PanelBackdrop::~PanelBackdrop() { this->release(); }

void PanelBackdrop::attach(QQuickWindow* window, HWND hwnd) {
	if (!enabled() || (window == this->window && hwnd == this->hwnd)) return;
	this->release();
	this->window = window;
	this->hwnd = hwnd;
	if (window == nullptr || hwnd == nullptr) return;
	this->windowContext = std::make_unique<QObject>();
	auto* context = this->windowContext.get();
	QObject::connect(
	    window,
	    &QQuickWindow::afterRendering,
	    context,
	    [state = this->state, window] { state->render(window); },
	    Qt::DirectConnection
	);
	const auto moved = [this] { this->refresh(true); };
	QObject::connect(window, &QWindow::xChanged, context, moved);
	QObject::connect(window, &QWindow::yChanged, context, moved);
	QObject::connect(window, &QWindow::screenChanged, context, moved);
	QObject::connect(window, &QWindow::widthChanged, context, moved);
	QObject::connect(window, &QWindow::heightChanged, context, moved);
	QObject::connect(window, &QWindow::visibleChanged, context, moved);
	this->refresh(false);
}

void PanelBackdrop::setInputMask(const QRegion& region, bool hasMask) {
	if (region == this->mask && hasMask == this->hasMask) return;
	this->mask = region;
	this->hasMask = hasMask;
	this->refresh(false);
}

void PanelBackdrop::sendZones(bool on) {
	QList<QRect> zones;
	if (on && this->window != nullptr && this->hwnd != nullptr && this->window->isVisible()) {
		POINT client {};
		ClientToScreen(this->hwnd, &client);
		const auto scale = this->window->devicePixelRatio();
		const auto scaled = [scale, &client](const QRect& rect) {
			return QRectF(rect.x() * scale, rect.y() * scale, rect.width() * scale, rect.height() * scale)
			    .toAlignedRect()
			    .translated(client.x, client.y);
		};
		if (this->hasMask) {
			for (const auto& rect: this->mask) zones.append(scaled(rect));
		} else {
			zones.append(scaled(QRect(QPoint(), this->window->size())));
		}
	}
	if (this->zonesFor == this->hwnd && zones == this->zonesSent) return;
	// A panel that changed its native window takes its parts along.
	if (this->zonesFor != nullptr && this->zonesFor != this->hwnd) {
		WmMirror::instance()->send({
		    {QStringLiteral("t"), QStringLiteral("blurZones")},
		    {QStringLiteral("id"), static_cast<qint64>(reinterpret_cast<quintptr>(this->zonesFor))},
		    {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(this->zonesFor))},
		    {QStringLiteral("r"), QCborArray()},
		});
	}
	this->zonesFor = this->hwnd;
	this->zonesSent = zones;
	if (this->hwnd == nullptr) return;
	QCborArray list;
	for (const auto& zone: zones) list.append(QCborArray {zone.x(), zone.y(), zone.width(), zone.height()});
	WmMirror::instance()->send({
	    {QStringLiteral("t"), QStringLiteral("blurZones")},
	    {QStringLiteral("id"), static_cast<qint64>(reinterpret_cast<quintptr>(this->hwnd))},
	    {QStringLiteral("h"), static_cast<qint64>(reinterpret_cast<quintptr>(this->hwnd))},
	    {QStringLiteral("r"), list},
	});
}

void PanelBackdrop::release() {
	this->sendZones(false);
	this->windowContext.reset();
	this->window = nullptr;
	this->hwnd = nullptr;
	auto lock = std::lock_guard(this->state->mutex);
	this->state->wanted = {};
}

void PanelBackdrop::setNamespace(const QString& ns) {
	if (ns == this->ns) return;
	this->ns = ns;
	this->refresh(false);
}

void PanelBackdrop::refresh(bool redraw) {
	if (this->window == nullptr || this->hwnd == nullptr) return;
	const auto rule = WmMirror::instance()->layerRule(this->ns);
	auto wanted = State::Wanted {.on = rule.blur, .threshold = static_cast<float>(rule.ignoreAlpha.value_or(-1.0)), .hwnd = this->hwnd};
	if (wanted.on) {
		RECT rect {};
		GetWindowRect(this->hwnd, &rect);
		const auto panel = QRect(QPoint(rect.left, rect.top), QPoint(rect.right - 1, rect.bottom - 1));
		auto best = 0LL;
		for (const auto& picture: WmMirror::instance()->wallpaperBlur()) {
			const auto shared = picture.monitor.intersected(panel);
			const auto area = static_cast<long long>(shared.width()) * shared.height();
			if (area <= best && !(best == 0 && picture.monitor.contains(panel.center()))) continue;
			best = area;
			wanted.picture = picture.handle;
			wanted.painted = picture.painted;
			wanted.monitor = picture.monitor;
		}
	}
	bool changed = false;
	{
		auto lock = std::lock_guard(this->state->mutex);
		changed = this->state->wanted != wanted;
		if (changed && wanted.on != this->state->wanted.on)
			qCInfo(logBackdrop) << "Panel" << this->ns << (wanted.on ? "blurs" : "stops blurring") << "the wallpaper behind it,"
			                    << "ignore_alpha" << wanted.threshold << "picture" << (wanted.picture != 0);
		this->state->wanted = wanted;
	}
	if ((changed || (redraw && wanted.on)) && this->window != nullptr) this->window->update();
	this->sendZones(wanted.on);
}

} // namespace qs::windows
