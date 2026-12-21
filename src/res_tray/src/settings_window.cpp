#include "settings_window.hpp"

#include <d3d11.h>
#include <dwmapi.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace res::tray {

struct SettingsWindow::D3D {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swap = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ImGuiContext* imgui = nullptr;
};

namespace {
constexpr wchar_t kClass[] = L"ResonanceSettings";

void create_rtv(ID3D11Device* dev, IDXGISwapChain* swap, ID3D11RenderTargetView** rtv) {
    ID3D11Texture2D* back = nullptr;
    swap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) {
        dev->CreateRenderTargetView(back, nullptr, rtv);
        back->Release();
    }
}
} // namespace

void SettingsWindow::open(HINSTANCE inst) {
    if (hwnd_) {
        SetForegroundWindow(hwnd_);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_CLASSDC;
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd_ = CreateWindowExW(0, kClass, L"Resonance (M1 test window)", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                            CW_USEDEFAULT, 900, 640, nullptr, nullptr, inst, this);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    if (!create_device()) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return;
    }
    close_requested_ = false;
    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
}

void SettingsWindow::close() {
    if (!hwnd_) return;
    destroy_device();
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    probe_.clear();
    probe_index_ = -1;
    // Give freed memory back to the OS so idle RAM drops when the window closes.
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

bool SettingsWindow::create_device() {
    d3d_ = new D3D;
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd_;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &d3d_->swap, &d3d_->device, &got,
                                               &d3d_->context);
    if (hr == DXGI_ERROR_UNSUPPORTED) // no GPU (e.g. a VM without 3D): software rasterizer
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                           &sd, &d3d_->swap, &d3d_->device, &got, &d3d_->context);
    if (FAILED(hr)) {
        delete d3d_;
        d3d_ = nullptr;
        return false;
    }
    create_rtv(d3d_->device, d3d_->swap, &d3d_->rtv);

    IMGUI_CHECKVERSION();
    d3d_->imgui = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no imgui.ini next to the exe
    ImGui::StyleColorsDark();
    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(d3d_->device, d3d_->context);
    return true;
}

void SettingsWindow::destroy_device() {
    if (!d3d_) return;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(d3d_->imgui);
    if (d3d_->rtv) d3d_->rtv->Release();
    if (d3d_->swap) d3d_->swap->Release();
    if (d3d_->context) d3d_->context->Release();
    if (d3d_->device) d3d_->device->Release();
    delete d3d_;
    d3d_ = nullptr;
}

LRESULT CALLBACK SettingsWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return TRUE;
    switch (msg) {
    case WM_SIZE:
        if (self && self->d3d_ && wp != SIZE_MINIMIZED) {
            if (self->d3d_->rtv) {
                self->d3d_->rtv->Release();
                self->d3d_->rtv = nullptr;
            }
            self->d3d_->swap->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0);
            create_rtv(self->d3d_->device, self->d3d_->swap, &self->d3d_->rtv);
        }
        return 0;
    case WM_CLOSE:
        if (self) self->close_requested_ = true; // destroyed from frame(), outside this callback
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void SettingsWindow::draw_ui() {
    using namespace res::device;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

    std::lock_guard lock(state_.mutex);
    ImGui::TextUnformatted("Devices (live; plug or unplug something to see it update)");
    ImGui::Separator();

    if (ImGui::BeginTable("devices", 5,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp |
                              ImGuiTableFlags_ScrollY,
                          {0, ImGui::GetContentRegionAvail().y * 0.55f})) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Device", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Windows format (bitrate)", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (int i = 0; i < static_cast<int>(state_.devices.size()); ++i) {
            const auto& d = state_.devices[i];
            if (d.state == State::NotPresent) continue; // hide ghosts of devices not connected
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%s%s", d.name.c_str(), d.is_default ? "  (default)" : "");
            ImGui::TableNextColumn();
            ImGui::Text("%s %s", to_string(d.flow), d.form_factor.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(to_string(d.state));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(d.device_format ? describe(*d.device_format).c_str() : "-");
            ImGui::TableNextColumn();
            if (d.state == State::Active && ImGui::SmallButton("Supported formats")) {
                probe_index_ = i;
                const std::uint16_t ch = d.mix_format ? d.mix_format->channels : std::uint16_t{2};
                probe_ = backend_.probe(d.id, standard_candidates(ch));
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (probe_index_ >= 0 && probe_index_ < static_cast<int>(state_.devices.size())) {
        const auto& d = state_.devices[probe_index_];
        ImGui::Text("Hardware accepts (exclusive mode) on %s:", d.name.c_str());
        if (d.device_format && d.mix_format && d.device_format->sample_rate != d.mix_format->sample_rate)
            ImGui::TextColored({1, 0.7f, 0.2f, 1}, "Windows is resampling between the engine and this device.");
        int n = 0;
        for (const auto& r : probe_)
            if (r.supported) {
                ImGui::BulletText("%s", describe(r.format).c_str());
                ++n;
            }
        if (n == 0) ImGui::TextDisabled("None reported (device busy in exclusive mode, or it blocks probing).");
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Device events");
    ImGui::BeginChild("events", {0, 0}, ImGuiChildFlags_Borders);
    for (const auto& e : state_.events) ImGui::TextUnformatted(e.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::End();
}

bool SettingsWindow::frame() {
    if (!hwnd_) return false;
    if (close_requested_) {
        close();
        return false;
    }
    {
        std::lock_guard lock(state_.mutex);
        if (state_.devices_dirty) {
            probe_index_ = -1; // indices may have shifted
            probe_.clear();
            state_.devices_dirty = false;
        }
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    draw_ui();
    ImGui::Render();
    const float clear[4] = {0.08f, 0.08f, 0.09f, 1.0f};
    d3d_->context->OMSetRenderTargets(1, &d3d_->rtv, nullptr);
    d3d_->context->ClearRenderTargetView(d3d_->rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    d3d_->swap->Present(1, 0); // vsync: no busy rendering
    return true;
}

} // namespace res::tray
