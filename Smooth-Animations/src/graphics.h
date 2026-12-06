#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <memory>
#include <type_traits>
#include <vector>

using Microsoft::WRL::ComPtr;

enum class Edge : int { bottom, top, right, left };

struct Anchor {
    float x;
    float y;
    float width;
    Edge edge;
};

struct Display {
    HMONITOR monitor;
    RECT bounds;
    RECT workArea;
};

struct DesktopBitmap {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ original = nullptr;
    DWORD* pixels = nullptr;
    UINT width = 0;
    UINT height = 0;

    ~DesktopBitmap();
    bool Initialize(UINT width, UINT height);
};

struct DesktopFrame {
    ComPtr<ID3D11ShaderResourceView> image;
    RECT bounds = {};
};

struct BackdropSamples {
    RECT bounds = {};
    std::vector<DWORD> pixels;
    size_t stride = 0;

    void Read(const DesktopBitmap& bitmap, RECT area);
    bool Changed(const DesktopBitmap& bitmap, RECT area) const;
};

LONGLONG ClockNow();
LONGLONG ClockMilliseconds(int milliseconds);
RECT WindowBounds(HWND window);
bool GetDisplay(HMONITOR monitor, Display& display);
std::unique_ptr<DesktopBitmap> CaptureDesktop(RECT area, int maxWidth, int maxHeight);

class Graphics {
public:
    ~Graphics();
    HRESULT Initialize(HWND overlay);
    HRESULT CaptureBackdrop(RECT area, DesktopFrame& result, BackdropSamples& samples);
    HRESULT CaptureWindow(RECT area, const BackdropSamples& samples, DesktopFrame& result);
    HRESULT CaptureVisible(RECT area, DesktopFrame& result);
    HRESULT Upload(const DesktopBitmap& bitmap, RECT area, DesktopFrame& result);
    HRESULT Prepare(RECT bounds);
    HRESULT ReleaseSurface();
    HRESULT Draw(const DesktopFrame* frame, const DesktopFrame* background,
                 Anchor anchor = {}, float progress = 0, bool settling = false);
    void Reveal();
    void Hide();

private:
    struct FreeModule {
        void operator()(HMODULE module) const { FreeLibrary(module); }
    };
    using SystemModule = std::unique_ptr<std::remove_pointer_t<HMODULE>, FreeModule>;

    // COM objects must be released before their implementations are unloaded.
    SystemModule dxgi_;
    SystemModule d3d_;
    SystemModule dcomp_;
    HWND overlay_ = nullptr;
    RECT bounds_ = {};
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIFactory2> factory_;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11RenderTargetView> renderTarget_;
    ComPtr<ID3D11VertexShader> vertexShader_;
    ComPtr<ID3D11PixelShader> pixelShader_;
    ComPtr<ID3D11Buffer> constants_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11RasterizerState> rasterizer_;
    ComPtr<ID3D11BlendState> blend_;
};
