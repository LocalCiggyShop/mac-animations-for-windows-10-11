#include "graphics.h"

#include "genie_vs.h"
#include "genie_ps.h"

#include <dxgi1_6.h>
#include <dwmapi.h>

#include <algorithm>

namespace {

constexpr int strips = 48;

struct ShaderParameters {
    float left, top, width, height;
    float anchorX, anchorY, anchorWidth, edge;
    float cropX, cropY, cropWidth, cropHeight;
    float outputWidth, outputHeight, progress, warp;
};

}  // namespace

LONGLONG ClockNow() {
    LARGE_INTEGER time;
    QueryPerformanceCounter(&time);
    return time.QuadPart;
}

LONGLONG ClockMilliseconds(int milliseconds) {
    static const auto frequency = [] {
        LARGE_INTEGER value;
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    return frequency * milliseconds / 1000;
}

RECT WindowBounds(HWND window) {
    RECT bounds = {};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        GetWindowRect(window, &bounds);
    }
    return bounds;
}

DesktopBitmap::~DesktopBitmap() {
    if (original && original != HGDI_ERROR) SelectObject(dc, original);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
}

bool DesktopBitmap::Initialize(UINT pixelWidth, UINT pixelHeight) {
    dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = pixelWidth;
    info.bmiHeader.biHeight = -static_cast<LONG>(pixelHeight);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    pixels = static_cast<DWORD*>(bits);
    if (!bitmap) return false;
    width = pixelWidth;
    height = pixelHeight;
    original = SelectObject(dc, bitmap);
    return original && original != HGDI_ERROR;
}

HRESULT Graphics::Initialize(HWND overlay) {
    overlay_ = overlay;
    dxgi_.reset(LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    d3d_.reset(LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    dcomp_.reset(LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!dxgi_ || !d3d_ || !dcomp_) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);

    const auto createDevice = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(
        GetProcAddress(d3d_.get(), "D3D11CreateDevice"));
    const auto createComposition = reinterpret_cast<decltype(&DCompositionCreateDevice)>(
        GetProcAddress(dcomp_.get(), "DCompositionCreateDevice"));
    const auto createFactory = reinterpret_cast<decltype(&CreateDXGIFactory2)>(
        GetProcAddress(dxgi_.get(), "CreateDXGIFactory2"));
    if (!createDevice || !createComposition || !createFactory) return E_NOINTERFACE;

    ComPtr<IDXGIAdapter> preferred;
    ComPtr<IDXGIFactory6> adapters;
    if (SUCCEEDED(createFactory(0, IID_PPV_ARGS(adapters.GetAddressOf())))) {
        adapters->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
                                             IID_PPV_ARGS(preferred.GetAddressOf()));
    }

    HRESULT result = E_FAIL;
    if (preferred) {
        result = createDevice(preferred.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            device_.GetAddressOf(), nullptr, context_.GetAddressOf());
    }
    if (FAILED(result)) {
        result = createDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            device_.ReleaseAndGetAddressOf(), nullptr, context_.ReleaseAndGetAddressOf());
    }
    if (FAILED(result)) return result;

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(result = device_.As(&dxgiDevice))) return result;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(result = dxgiDevice->GetAdapter(adapter.GetAddressOf()))) return result;
    if (FAILED(result = adapter->GetParent(IID_PPV_ARGS(factory_.GetAddressOf())))) return result;
    ComPtr<IDXGIDevice1> frameQueue;
    if (SUCCEEDED(dxgiDevice.As(&frameQueue))) frameQueue->SetMaximumFrameLatency(1);
    if (FAILED(result = createComposition(dxgiDevice.Get(),
        IID_PPV_ARGS(composition_.GetAddressOf())))) return result;
    if (FAILED(result = composition_->CreateTargetForHwnd(overlay_, TRUE, target_.GetAddressOf()))) {
        return result;
    }
    if (FAILED(result = composition_->CreateVisual(visual_.GetAddressOf()))) return result;
    if (FAILED(result = target_->SetRoot(visual_.Get()))) return result;

    if (FAILED(result = device_->CreateVertexShader(GenieVertex, sizeof(GenieVertex),
        nullptr, vertexShader_.GetAddressOf()))) return result;
    if (FAILED(result = device_->CreatePixelShader(GeniePixel, sizeof(GeniePixel),
        nullptr, pixelShader_.GetAddressOf()))) return result;

    D3D11_BUFFER_DESC buffer = {};
    buffer.ByteWidth = sizeof(ShaderParameters);
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(result = device_->CreateBuffer(&buffer, nullptr, constants_.GetAddressOf()))) return result;

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxAnisotropy = 1;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(result = device_->CreateSamplerState(&sampler, sampler_.GetAddressOf()))) return result;

    D3D11_RASTERIZER_DESC rasterizer = {};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = TRUE;
    if (FAILED(result = device_->CreateRasterizerState(&rasterizer, rasterizer_.GetAddressOf()))) return result;

    D3D11_BLEND_DESC blend = {};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    return device_->CreateBlendState(&blend, blend_.GetAddressOf());
}

Graphics::~Graphics() {
    if (visual_) visual_->SetContent(nullptr);
    if (composition_) composition_->Commit();
    if (context_) {
        context_->ClearState();
        renderTarget_.Reset();
        swapChain_.Reset();
        context_->Flush();
    }
    ComPtr<IDXGIDevice3> deviceToTrim;
    if (device_ && SUCCEEDED(device_.As(&deviceToTrim))) deviceToTrim->Trim();
}

bool GetDisplay(HMONITOR monitor, Display& display) {
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
    display = {monitor, info.rcMonitor, info.rcWork};
    return true;
}

namespace {
constexpr int sampleSpacing = 8;

int FirstSample(int offset) {
    return (offset + sampleSpacing - 1) / sampleSpacing * sampleSpacing;
}
}

void BackdropSamples::Read(const DesktopBitmap& bitmap, RECT area) {
    bounds = area;
    stride = (bitmap.width + sampleSpacing - 1) / sampleSpacing;
    pixels.resize(stride * ((bitmap.height + sampleSpacing - 1) / sampleSpacing));
    auto output = pixels.begin();
    for (UINT y = 0; y < bitmap.height; y += sampleSpacing) {
        for (UINT x = 0; x < bitmap.width; x += sampleSpacing) {
            *output++ = bitmap.pixels[y * bitmap.width + x] & 0xffffff;
        }
    }
}

bool BackdropSamples::Changed(const DesktopBitmap& bitmap, RECT area) const {
    const int left = area.left - bounds.left;
    const int top = area.top - bounds.top;
    if (left < 0 || top < 0 || area.right > bounds.right || area.bottom > bounds.bottom) return false;
    const int width = area.right - area.left;
    const int height = area.bottom - area.top;
    const int dx = std::max(sampleSpacing, width / (12 * sampleSpacing) * sampleSpacing);
    const int dy = std::max(sampleSpacing, height / (12 * sampleSpacing) * sampleSpacing);
    int changes = 0;
    for (int y = FirstSample(top + height / 4); y < top + height * 3 / 4; y += dy) {
        for (int x = FirstSample(left + width / 4); x < left + width * 3 / 4; x += dx) {
            const DWORD before = pixels[y / sampleSpacing * stride + x / sampleSpacing];
            const DWORD after = bitmap.pixels[(y - top) * width + x - left] & 0xffffff;
            if (before != after && ++changes >= 8) return true;
        }
    }
    return false;
}

std::unique_ptr<DesktopBitmap> CaptureDesktop(RECT area, int maxWidth, int maxHeight) {
    if (IsRectEmpty(&area)) return {};
    const int width = area.right - area.left;
    const int height = area.bottom - area.top;
    const double scale = std::min({1.0, static_cast<double>(maxWidth) / width,
                                       static_cast<double>(maxHeight) / height});
    auto bitmap = std::make_unique<DesktopBitmap>();
    if (!bitmap->Initialize(std::max(1, static_cast<int>(width * scale)),
                            std::max(1, static_cast<int>(height * scale)))) return {};
    const HDC screen = GetDC(nullptr);
    if (!screen) return {};
    BOOL copied;
    if (scale == 1.0) {
        copied = BitBlt(bitmap->dc, 0, 0, width, height, screen, area.left, area.top,
                        SRCCOPY | CAPTUREBLT);
    } else {
        SetStretchBltMode(bitmap->dc, HALFTONE);
        SetBrushOrgEx(bitmap->dc, 0, 0, nullptr);
        copied = StretchBlt(bitmap->dc, 0, 0, bitmap->width, bitmap->height, screen,
                            area.left, area.top, width, height, SRCCOPY | CAPTUREBLT);
    }
    ReleaseDC(nullptr, screen);
    if (!copied) return {};
    GdiFlush();
    return bitmap;
}

HRESULT Graphics::CaptureBackdrop(RECT area, DesktopFrame& result, BackdropSamples& samples) {
    const auto bitmap = CaptureDesktop(area, area.right - area.left, area.bottom - area.top);
    if (!bitmap) return S_FALSE;
    samples.Read(*bitmap, area);
    return Upload(*bitmap, area, result);
}

HRESULT Graphics::CaptureWindow(RECT area, const BackdropSamples& samples, DesktopFrame& result) {
    const auto bitmap = CaptureDesktop(area, area.right - area.left, area.bottom - area.top);
    if (!bitmap || !samples.Changed(*bitmap, area)) return S_FALSE;
    return Upload(*bitmap, area, result);
}

HRESULT Graphics::CaptureVisible(RECT area, DesktopFrame& result) {
    const auto bitmap = CaptureDesktop(area, 960, 640);
    if (!bitmap) return S_FALSE;
    return Upload(*bitmap, area, result);
}

HRESULT Graphics::Upload(const DesktopBitmap& bitmap, RECT area, DesktopFrame& result) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = bitmap.width;
    desc.Height = bitmap.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA pixels = {bitmap.pixels, bitmap.width * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> image;
    HRESULT status = device_->CreateTexture2D(&desc, &pixels, texture.GetAddressOf());
    if (FAILED(status)) return status;
    status = device_->CreateShaderResourceView(texture.Get(), nullptr, image.GetAddressOf());
    if (FAILED(status)) return status;
    result.image = std::move(image);
    result.bounds = area;
    return S_OK;
}

HRESULT Graphics::Prepare(RECT bounds) {
    if (IsRectEmpty(&bounds)) return E_INVALIDARG;
    const LONG width = bounds.right - bounds.left;
    const LONG height = bounds.bottom - bounds.top;
    if (!EqualRect(&bounds_, &bounds) &&
        !SetWindowPos(overlay_, HWND_TOPMOST, bounds.left, bounds.top, width, height, SWP_NOACTIVATE)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    if (!swapChain_ || width != bounds_.right - bounds_.left ||
        height != bounds_.bottom - bounds_.top) {
        HRESULT result;
        ComPtr<IDXGISwapChain1> chain;
        ComPtr<ID3D11RenderTargetView> renderTarget;
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(result = factory_->CreateSwapChainForComposition(device_.Get(), &desc,
            nullptr, chain.GetAddressOf()))) return result;
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(result = chain->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf())))) return result;
        if (FAILED(result = device_->CreateRenderTargetView(buffer.Get(), nullptr,
            renderTarget.GetAddressOf()))) return result;
        if (FAILED(result = visual_->SetContent(chain.Get()))) return result;
        if (FAILED(result = composition_->Commit())) {
            // Prepare failures cause the controller to discard the renderer, including its visual.
            return result;
        }
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        renderTarget_ = std::move(renderTarget);
        swapChain_ = std::move(chain);
    }

    bounds_ = bounds;
    return S_OK;
}

HRESULT Graphics::ReleaseSurface() {
    if (!swapChain_) return S_OK;
    HRESULT status = visual_->SetContent(nullptr);
    if (SUCCEEDED(status)) status = composition_->Commit();
    if (FAILED(status)) return status;
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    renderTarget_.Reset();
    swapChain_.Reset();
    context_->Flush();
    return S_OK;
}

HRESULT Graphics::Draw(const DesktopFrame* frame, const DesktopFrame* background,
                       Anchor anchor, float progress, bool settling) {
    if (!renderTarget_ || !swapChain_) return E_UNEXPECTED;
    const float outputWidth = static_cast<float>(bounds_.right - bounds_.left);
    const float outputHeight = static_cast<float>(bounds_.bottom - bounds_.top);
    const float clear[] = {0, 0, 0, 0};
    context_->OMSetRenderTargets(1, renderTarget_.GetAddressOf(), nullptr);
    context_->OMSetBlendState(blend_.Get(), nullptr, 0xffffffff);
    context_->ClearRenderTargetView(renderTarget_.Get(), clear);
    const D3D11_VIEWPORT viewport = {0, 0, outputWidth, outputHeight, 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->RSSetState(rasterizer_.Get());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vertexShader_.Get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    context_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());

    const auto drawFrame = [&](const DesktopFrame& picture, RECT area, bool warp) {
        const auto& source = picture.bounds;
        const float sourceWidth = static_cast<float>(source.right - source.left);
        const float sourceHeight = static_cast<float>(source.bottom - source.top);
        const float width = static_cast<float>(area.right - area.left);
        const float height = static_cast<float>(area.bottom - area.top);
        const ShaderParameters parameters = {
            static_cast<float>(area.left - bounds_.left),
            static_cast<float>(area.top - bounds_.top), width, height,
            anchor.x - bounds_.left, anchor.y - bounds_.top, anchor.width,
            static_cast<float>(anchor.edge),
            (area.left - source.left) / sourceWidth, (area.top - source.top) / sourceHeight,
            width / sourceWidth, height / sourceHeight,
            outputWidth, outputHeight, progress, warp ? (settling ? 2.0f : 1.0f) : 0.0f
        };
        context_->UpdateSubresource(constants_.Get(), 0, nullptr, &parameters, 0, 0);
        context_->PSSetShaderResources(0, 1, picture.image.GetAddressOf());
        context_->Draw(2 * (strips + 1), 0);
    };
    if (background) {
        RECT area = background->bounds;
        if (frame) IntersectRect(&area, &frame->bounds, &background->bounds);
        if (!IsRectEmpty(&area)) drawFrame(*background, area, false);
    }
    if (frame) drawFrame(*frame, frame->bounds, true);
    ID3D11ShaderResourceView* empty = nullptr;
    context_->PSSetShaderResources(0, 1, &empty);
    return swapChain_->Present(1, 0);
}

void Graphics::Reveal() {
    if (!IsWindowVisible(overlay_)) ShowWindow(overlay_, SW_SHOWNOACTIVATE);
}

void Graphics::Hide() {
    if (overlay_) ShowWindow(overlay_, SW_HIDE);
}
