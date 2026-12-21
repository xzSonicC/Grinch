// D3D11 rendering for the launcher and standalone external window.
#include "desktop/desktop.h"
#include "core/theme.h"
#include "core/util.h"

#include <d3d11.h>
#include <dxgi1_3.h>
#include <algorithm>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

namespace grinch::desktop {

Dx11 g_dx;

bool dxInit() {
  HRESULT hr;

  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  D3D_FEATURE_LEVEL fl;
  hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                         D3D11_SDK_VERSION, &g_dx.device, &fl, &g_dx.ctx);
  if (FAILED(hr)) // headless VMs
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0,
                          D3D11_SDK_VERSION, &g_dx.device, &fl, &g_dx.ctx);
  if (FAILED(hr)) { dlogf("dx11: D3D11CreateDevice hr=%08lx", (unsigned long)hr); return false; }

  IDXGIDevice* dxgiDev = nullptr;
  if (FAILED(hr = g_dx.device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev))) {
    dlogf("dx11: QueryInterface(IDXGIDevice) hr=%08lx", (unsigned long)hr);
    return false;
  }

  RECT rc;
  GetClientRect(g_state.hwnd, &rc);
  g_dx.width = std::max(1L, rc.right - rc.left);
  g_dx.height = std::max(1L, rc.bottom - rc.top);

  // factory: via the adapter (device -> factory directly is E_NOINTERFACE on
  // some DXGI versions)
  IDXGIFactory2* factory = nullptr;
  {
    IDXGIAdapter* adapter = nullptr;
    if (FAILED(hr = dxgiDev->GetAdapter(&adapter))) {
      dlogf("dx11: GetAdapter hr=%08lx", (unsigned long)hr);
      dxgiDev->Release();
      return false;
    }
    hr = adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
    adapter->Release();
    if (FAILED(hr)) {
      dlogf("dx11: adapter->GetParent(factory2) hr=%08lx", (unsigned long)hr);
      dxgiDev->Release();
      return false;
    }
  }

  DXGI_SWAP_CHAIN_DESC1 sc{};
  sc.Width = (UINT)g_dx.width;
  sc.Height = (UINT)g_dx.height;
  sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sc.Stereo = FALSE;
  sc.SampleDesc.Count = 1;
  sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sc.BufferCount = 2;
  sc.Scaling = DXGI_SCALING_STRETCH;
  sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  sc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

  hr = factory->CreateSwapChainForHwnd(g_dx.device, g_state.hwnd, &sc, nullptr, nullptr, &g_dx.swap);
  if (SUCCEEDED(hr)) factory->MakeWindowAssociation(g_state.hwnd, DXGI_MWA_NO_ALT_ENTER);
  factory->Release();
  dxgiDev->Release();
  if (FAILED(hr)) {
    dlogf("dx11: creating window swap chain failed (hr=%08lx)", (unsigned long)hr);
    return false;
  }
  dxResize();
  return g_dx.rtv != nullptr;
}

void dxResize() {
  if (!g_dx.swap) return;
  g_dx.ctx->OMSetRenderTargets(0, nullptr, nullptr);
  if (g_dx.rtv) {
    g_dx.rtv->Release();
    g_dx.rtv = nullptr;
  }
  g_dx.swap->ResizeBuffers(0, (UINT)g_dx.width, (UINT)g_dx.height, DXGI_FORMAT_UNKNOWN, 0);

  ID3D11Texture2D* back = nullptr;
  if (SUCCEEDED(g_dx.swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back))) {
    g_dx.device->CreateRenderTargetView(back, nullptr, &g_dx.rtv);
    back->Release();
  }

}

void dxBeginFrame() {
  if (!g_dx.rtv) return;
  uint32_t bg = theme::BG0;
  float clear[] = {theme::b(bg), theme::g(bg), theme::r(bg), 1.f};
  g_dx.ctx->ClearRenderTargetView(g_dx.rtv, clear);
  g_dx.ctx->OMSetRenderTargets(1, &g_dx.rtv, nullptr);
}

void dxEndFrame() {
  g_dx.swap->Present(1, 0);
}

} // namespace grinch::desktop
