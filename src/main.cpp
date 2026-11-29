#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdint>
#include <vector>
#include <string>
#include <mutex>
#include <atomic>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#pragma comment(lib, "d3d11.lib")

// ═══════════════════════════════════════════
// Offsets — заменяются скриптом в GitHub Actions
// ═══════════════════════════════════════════
namespace offsets {
    constexpr uintptr_t dwEntityList            = 40977840;
    constexpr uintptr_t dwLocalPlayerPawn       = 39185080;
    constexpr uintptr_t dwLocalPlayerController = 39019264;
    constexpr uintptr_t dwViewMatrix            = 39207888;
    constexpr uintptr_t dwGameRules             = 29050440;
    constexpr uintptr_t dwPlantedC4             = 38555496;
}

namespace schema {
    constexpr uintptr_t m_hPlayerPawn     = 0x7FC;
    constexpr uintptr_t m_iHealth         = 0x344;
    constexpr uintptr_t m_iTeamNum        = 0x3E3;
    constexpr uintptr_t m_pGameSceneNode  = 0x338;
    constexpr uintptr_t m_vecAbsOrigin    = 0xD0;
    constexpr uintptr_t m_bControllingBot = 0x745;
    constexpr uintptr_t m_iszPlayerName   = 0x648;
    constexpr uintptr_t m_lifeState       = 0x354;
}

// ═══════════════════════════════════════════
// Globals
// ═══════════════════════════════════════════
HMODULE     g_hModule            = nullptr;
HWND        g_hWnd               = nullptr;
ID3D11Device*           g_pd3dDevice        = nullptr;
ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
ID3D11RenderTargetView* g_pRenderTargetView = nullptr;

std::atomic<bool> g_ShowMenu     { true };
std::atomic<bool> g_Running      { true };
std::atomic<bool> g_ShouldUnload { false };

bool    g_ESPEnabled   = true;
bool    g_ESPPlayers   = true;
bool    g_ESPBots      = true;
bool    g_ESPBox       = true;
bool    g_ESPHealth    = true;
bool    g_ESPName      = true;
bool    g_ESPSnaplines = false;
float   g_ESPBoxThick  = 2.0f;
ImVec4  g_ColorEnemy   = ImVec4(1.0f, 0.2f, 0.2f, 1.0f);
ImVec4  g_ColorAlly    = ImVec4(0.2f, 1.0f, 0.2f, 1.0f);
ImVec4  g_ColorBot     = ImVec4(1.0f, 0.8f, 0.0f, 1.0f);

uintptr_t g_ClientBase = 0;
std::mutex g_RenderMutex;

typedef HRESULT(__stdcall* Present_t)(IDXGISwapChain*, UINT, UINT);
Present_t oPresent = nullptr;

// ═══════════════════════════════════════════
// Safe memory read with SEH
// ═══════════════════════════════════════════
template<typename T>
T SafeRead(uintptr_t addr) {
    if (!addr) return T{};
    __try {
        return *reinterpret_cast<T*>(addr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return T{};
    }
}

template<typename T>
bool SafeReadInto(uintptr_t addr, T* out) {
    if (!addr) return false;
    __try {
        *out = *reinterpret_cast<T*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ═══════════════════════════════════════════
// Math
// ═══════════════════════════════════════════
struct Vector3 {
    float x, y, z;
    Vector3 operator-(const Vector3& v) const { return {x-v.x, y-v.y, z-v.z}; }
    Vector3 operator+(const Vector3& v) const { return {x+v.x, y+v.y, z+v.z}; }
};

struct Matrix4x4 { float m[4][4]; };

bool WorldToScreen(const Vector3& world, Vector3& screen) {
    if (!g_ClientBase) return false;
    auto vm = SafeRead<Matrix4x4>(g_ClientBase + offsets::dwViewMatrix);

    float w = vm.m[3][0]*world.x + vm.m[3][1]*world.y + vm.m[3][2]*world.z + vm.m[3][3];
    if (w < 0.01f) return false;

    float invW = 1.0f / w;
    screen.x = (vm.m[0][0]*world.x + vm.m[0][1]*world.y + vm.m[0][2]*world.z + vm.m[0][3]) * invW;
    screen.y = (vm.m[1][0]*world.x + vm.m[1][1]*world.y + vm.m[1][2]*world.z + vm.m[1][3]) * invW;

    RECT rect;
    GetClientRect(g_hWnd, &rect);
    float sw = (float)(rect.right - rect.left);
    float sh = (float)(rect.bottom - rect.top);

    screen.x = (screen.x * 0.5f + 0.5f) * sw;
    screen.y = (1.0f - (screen.y * 0.5f + 0.5f)) * sh;
    return true;
}

// ═══════════════════════════════════════════
// Entity
// ═══════════════════════════════════════════
struct Entity {
    uintptr_t controller;
    uintptr_t pawn;
    Vector3   origin;
    int       health;
    int       team;
    bool      isBot;
    char      name[32];
};

std::vector<Entity> GetEntities() {
    std::vector<Entity> result;
    if (!g_ClientBase) return result;

    auto entityList = SafeRead<uintptr_t>(g_ClientBase + offsets::dwEntityList);
    if (!entityList) return result;

    auto localPawn = SafeRead<uintptr_t>(g_ClientBase + offsets::dwLocalPlayerPawn);

    for (int i = 0; i < 64; i++) {
        auto entry = SafeRead<uintptr_t>(entityList + 0x8 * (i + 1));
        if (!entry) continue;

        auto controller = SafeRead<uintptr_t>(entry + 0x78);
        if (!controller) continue;

        auto pawnHandle = SafeRead<uintptr_t>(controller + schema::m_hPlayerPawn);
        if (!pawnHandle) continue;

        auto listEntry = SafeRead<uintptr_t>(entityList + 0x8 * ((pawnHandle & 0x7FFF) >> 9));
        if (!listEntry) continue;

        auto pawn = SafeRead<uintptr_t>(listEntry + 0x78 * (pawnHandle & 0x1FF));
        if (!pawn) continue;

        // skip local player
        if (pawn == localPawn) continue;

        auto lifeState = SafeRead<uint8_t>(pawn + schema::m_lifeState);
        if (lifeState != 0) continue;

        auto health = SafeRead<int>(pawn + schema::m_iHealth);
        if (health <= 0) continue;

        auto team = SafeRead<int>(pawn + schema::m_iTeamNum);
        if (team != 2 && team != 3) continue;

        auto sceneNode = SafeRead<uintptr_t>(pawn + schema::m_pGameSceneNode);
        if (!sceneNode) continue;

        Vector3 origin{};
        if (!SafeReadInto(sceneNode + schema::m_vecAbsOrigin, &origin)) continue;

        bool isBot = SafeRead<bool>(controller + schema::m_bControllingBot);

        Entity ent{};
        ent.controller = controller;
        ent.pawn       = pawn;
        ent.origin     = origin;
        ent.health     = health;
        ent.team       = team;
        ent.isBot      = isBot;
        SafeReadInto(controller + schema::m_iszPlayerName, ent.name);
        ent.name[31] = '\0';

        result.push_back(ent);
    }
    return result;
}

int GetLocalTeam() {
    if (!g_ClientBase) return 0;
    auto lp = SafeRead<uintptr_t>(g_ClientBase + offsets::dwLocalPlayerPawn);
    if (!lp) return 0;
    return SafeRead<int>(lp + schema::m_iTeamNum);
}

// ═══════════════════════════════════════════
// ESP Drawing
// ═══════════════════════════════════════════
void DrawESP() {
    if (!g_ESPEnabled) return;

    int localTeam = GetLocalTeam();
    auto entities = GetEntities();
    auto* dl = ImGui::GetBackgroundDrawList();

    for (const auto& ent : entities) {
        if (!g_ESPPlayers && !ent.isBot) continue;
        if (!g_ESPBots && ent.isBot) continue;

        Vector3 head3d = { ent.origin.x, ent.origin.y, ent.origin.z + 72.0f };
        Vector3 feet3d = { ent.origin.x, ent.origin.y, ent.origin.z };
        Vector3 head2d, feet2d;

        if (!WorldToScreen(head3d, head2d)) continue;
        if (!WorldToScreen(feet3d, feet2d)) continue;

        bool ally = (ent.team == localTeam);
        ImVec4 col4 = ent.isBot ? g_ColorBot : (ally ? g_ColorAlly : g_ColorEnemy);
        ImU32 col = ImGui::ColorConvertFloat4ToU32(col4);

        float height = feet2d.y - head2d.y;
        float width  = height * 0.45f;
        float left   = head2d.x - width * 0.5f;
        float top    = head2d.y;
        float right  = head2d.x + width * 0.5f;
        float bottom = feet2d.y;

        if (g_ESPBox) {
            dl->AddRect({left, top}, {right, bottom}, IM_COL32(0,0,0,200), 0.f, 0, g_ESPBoxThick + 1.f);
            dl->AddRect({left, top}, {right, bottom}, col, 0.f, 0, g_ESPBoxThick);
        }

        if (g_ESPHealth) {
            float hpFrac = (float)ent.health / 100.0f;
            if (hpFrac > 1.0f) hpFrac = 1.0f;
            float barH   = bottom - top;
            float fillH  = barH * hpFrac;
            float barX   = left - 6.0f;

            dl->AddRectFilled({barX, top}, {barX + 4.0f, bottom}, IM_COL32(40,40,40,180));
            dl->AddRectFilled({barX, bottom - fillH}, {barX + 4.0f, bottom},
                hpFrac > 0.5f  ? IM_COL32(0,220,0,255)   :
                hpFrac > 0.25f ? IM_COL32(255,180,0,255) :
                                 IM_COL32(255,40,40,255));
            dl->AddRect({barX, top}, {barX + 4.0f, bottom}, IM_COL32(0,0,0,200));
        }

        if (g_ESPName && ent.name[0]) {
            ImVec2 ts = ImGui::CalcTextSize(ent.name);
            dl->AddText({head2d.x - ts.x*0.5f, top - ts.y - 2}, IM_COL32(255,255,255,220), ent.name);
        }

        if (g_ESPSnaplines) {
            RECT rc; GetClientRect(g_hWnd, &rc);
            float cx = (float)(rc.right - rc.left) * 0.5f;
            float cy = (float)(rc.bottom - rc.top);
            dl->AddLine({cx, cy}, {head2d.x, bottom}, col, 1.0f);
        }
    }
}

// ═══════════════════════════════════════════
// Menu
// ═══════════════════════════════════════════
void DrawMenu() {
    if (!g_ShowMenu.load()) return;

    ImGui::SetNextWindowSize({440, 420}, ImGuiCond_FirstUseEver);
    ImGui::Begin("CS2 Internal - Nyx Build", nullptr,
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);

    if (ImGui::CollapsingHeader("ESP", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Enable ESP", &g_ESPEnabled);
        ImGui::Indent(20.0f);
        ImGui::Checkbox("Players", &g_ESPPlayers);
        ImGui::SameLine();
        ImGui::Checkbox("Bots", &g_ESPBots);
        ImGui::Checkbox("Box", &g_ESPBox);
        ImGui::SameLine();
        ImGui::Checkbox("Health", &g_ESPHealth);
        ImGui::Checkbox("Name", &g_ESPName);
        ImGui::SameLine();
        ImGui::Checkbox("Snaplines", &g_ESPSnaplines);
        ImGui::SliderFloat("Box Thickness", &g_ESPBoxThick, 1.0f, 5.0f, "%.1f");
        ImGui::ColorEdit4("Enemy", (float*)&g_ColorEnemy, ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine();
        ImGui::ColorEdit4("Ally", (float*)&g_ColorAlly, ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine();
        ImGui::ColorEdit4("Bot", (float*)&g_ColorBot, ImGuiColorEditFlags_NoInputs);
        ImGui::Unindent(20.0f);
    }

    ImGui::Separator();

    if (ImGui::Button("Unload Cheat", {ImGui::GetContentRegionAvail().x, 30})) {
        g_ShouldUnload.store(true);
    }

    ImGui::Separator();
    ImGui::TextDisabled("Right Shift - toggle menu");
    ImGui::TextDisabled("Offsets: sezzyaep/CS2-OFFSETS (auto-update)");
    ImGui::TextDisabled("Build: GitHub Actions");

    ImGui::End();
}

// ═══════════════════════════════════════════
// Present Hook
// ═══════════════════════════════════════════
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

HRESULT __stdcall HookedPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    std::lock_guard<std::mutex> lock(g_RenderMutex);

    static bool init = false;
    if (!init) {
        if (SUCCEEDED(pSwapChain->GetDevice(__uuidof(ID3D11Device), (void**)&g_pd3dDevice))) {
            g_pd3dDevice->GetImmediateContext(&g_pd3dDeviceContext);

            DXGI_SWAP_CHAIN_DESC desc{};
            pSwapChain->GetDesc(&desc);
            g_hWnd = desc.OutputWindow;

            ID3D11Texture2D* back = nullptr;
            pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
            if (back) {
                g_pd3dDevice->CreateRenderTargetView(back, nullptr, &g_pRenderTargetView);
                back->Release();
            }

            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

            ImGui_ImplWin32_Init(g_hWnd);
            ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
            ImGui::StyleColorsDark();

            init = true;
        }
    }

    if (!init) return oPresent(pSwapChain, SyncInterval, Flags);

    // toggle menu via GetAsyncKeyState (reliable with raw input)
    static bool shiftWasDown = false;
    bool shiftDown = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
    if (shiftDown && !shiftWasDown) {
        g_ShowMenu.store(!g_ShowMenu.load());
    }
    shiftWasDown = shiftDown;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    DrawESP();
    DrawMenu();

    ImGui::Render();
    g_pd3dDeviceContext->OMSetRenderTargets(1, &g_pRenderTargetView, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    return oPresent(pSwapChain, SyncInterval, Flags);
}

// ═══════════════════════════════════════════
// WndProc - only for ImGui input
// ═══════════════════════════════════════════
WNDPROC oWndProc = nullptr;

LRESULT CALLBACK hkWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_ShowMenu.load()) {
        if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
            return 0;
    }
    return CallWindowProcA(oWndProc, hWnd, msg, wParam, lParam);
}

// ═══════════════════════════════════════════
// Find CS2 Window (multiple fallbacks)
// ═══════════════════════════════════════════
HWND FindCS2Window() {
    HWND hwnd = nullptr;
    while (!hwnd && g_Running.load()) {
        // try by title
        hwnd = FindWindowA(nullptr, "Counter-Strike 2");
        // try by SDL class
        if (!hwnd) hwnd = FindWindowA("SDL_app", nullptr);
        // try short title
        if (!hwnd) hwnd = FindWindowA(nullptr, "CS2");
        // brute force: find any window owned by this process
        if (!hwnd) {
            DWORD myPid = GetCurrentProcessId();
            HWND cur = nullptr;
            while ((cur = FindWindowExA(nullptr, cur, nullptr, nullptr)) != nullptr) {
                DWORD wndPid = 0;
                GetWindowThreadProcessId(cur, &wndPid);
                if (wndPid == myPid) {
                    hwnd = cur;
                    break;
                }
            }
        }
        if (!hwnd) Sleep(100);
    }
    return hwnd;
}

// ═══════════════════════════════════════════
// Main Thread
// ═══════════════════════════════════════════
DWORD WINAPI MainThread(LPVOID) {
    // wait for client.dll
    while (g_Running.load()) {
        g_ClientBase = (uintptr_t)GetModuleHandleA("client.dll");
        if (g_ClientBase) break;
        Sleep(100);
    }
    if (!g_ClientBase) { FreeLibraryAndExitThread(g_hModule, 0); return 0; }

    // find game window
    g_hWnd = FindCS2Window();
    if (!g_hWnd) { FreeLibraryAndExitThread(g_hModule, 0); return 0; }

    // create dummy device to grab DX11 vtable
    WNDCLASSEX wc{ sizeof(wc), CS_CLASSDC, DefWindowProc, 0, 0,
                   GetModuleHandle(nullptr), nullptr, nullptr, nullptr, nullptr,
                   "NyxDummy", nullptr };
    RegisterClassEx(&wc);
    HWND dummy = CreateWindowEx(0, wc.lpszClassName, "", WS_OVERLAPPEDWINDOW,
                                0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount        = 1;
    sd.BufferDesc.Format  = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow       = dummy;
    sd.SampleDesc.Count   = 1;
    sd.Windowed           = TRUE;
    sd.SwapEffect         = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* pSwap = nullptr;
    ID3D11Device* pDev    = nullptr;
    ID3D11DeviceContext* pCtx = nullptr;
    D3D_FEATURE_LEVEL fl;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &sd,
        &pSwap, &pDev, &fl, &pCtx);

    if (SUCCEEDED(hr) && pSwap) {
        void** vtable = *(void***)pSwap;
        oPresent = (Present_t)vtable[8];

        DWORD old;
        VirtualProtect(&vtable[8], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
        vtable[8] = (void*)HookedPresent;
        VirtualProtect(&vtable[8], sizeof(void*), old, &old);

        pSwap->Release();
        pDev->Release();
        pCtx->Release();
    }

    DestroyWindow(dummy);
    UnregisterClass(wc.lpszClassName, wc.hInstance);

    // hook wndproc for imgui input
    oWndProc = (WNDPROC)SetWindowLongPtr(g_hWnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);

    // main loop
    while (g_Running.load()) {
        if (g_ShouldUnload.load()) break;
        if (GetAsyncKeyState(VK_END) & 0x8000) break;
        Sleep(10);
    }

    // cleanup
    g_Running.store(false);
    SetWindowLongPtr(g_hWnd, GWLP_WNDPROC, (LONG_PTR)oWndProc);
    Sleep(100);

    if (g_pRenderTargetView) { g_pRenderTargetView->Release(); g_pRenderTargetView = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release();        g_pd3dDevice = nullptr; }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    FreeLibraryAndExitThread(g_hModule, 0);
    return 0;
}

// ═══════════════════════════════════════════
// Entry Point
// ═══════════════════════════════════════════
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
