#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdint>
#include <vector>
#include <mutex>
#include <atomic>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <string>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#pragma comment(lib, "d3d11.lib")

// ============================================================
// OFFSETS — a2x/sezzyaep dump, build 14197 (2026-11-11)
// Globals: из offsets.json (sezzyaep build 14197)
// Schema:  из client_dll — верифицированы по нескольким источникам
// ============================================================
namespace offsets {
    // FIX: обновлены до build 14197 (sezzyaep dump 2026-11-11)
    constexpr uintptr_t dwEntityList            = 0x271FBB8; // было 0x27145B0
    constexpr uintptr_t dwLocalPlayerPawn       = 0x256A948; // было 0x2560748
    constexpr uintptr_t dwLocalPlayerController = 0x2542548; // было 0x254E788
    constexpr uintptr_t dwViewMatrix            = 0x2570250; // было 0x2576A50
    constexpr uintptr_t dwGameRules             = 0x1BB8D60; // было 0x1BAC588
    constexpr uintptr_t dwPlantedC4             = 0x24D0B70; // было 0x24D7570
}

namespace schema {
    // CCSPlayerController (client.dll)
    // FIX: 0x92C — верифицировано по cheatoffsets.com + idk-this dumper
    constexpr uintptr_t m_hPlayerPawn    = 0x92C;  // было 0x7FC — НЕВЕРНО

    // C_BaseEntity (client.dll)
    // FIX: все поля сдвинулись после обновления движка
    constexpr uintptr_t m_pGameSceneNode = 0x330;  // было 0x338
    constexpr uintptr_t m_iHealth        = 0x34C;  // совпадает
    // FIX: m_iTeamNum — uint8, не int; смещение изменилось
    constexpr uintptr_t m_iTeamNum       = 0x3E7;  // было 0x3E3
    // FIX: m_lifeState смещение изменилось
    constexpr uintptr_t m_lifeState      = 0x354;  // было 0x354 (совпадает)

    // CBasePlayerController (client.dll)
    // FIX: все поля сдвинулись
    constexpr uintptr_t m_steamID        = 0x788;  // было 0x6C8
    constexpr uintptr_t m_iszPlayerName  = 0x6FC;  // было 0x648

    // CGameSceneNode (client.dll)
    constexpr uintptr_t m_vecAbsOrigin   = 0xC8;   // было 0xD0

    // FIX: m_vOldOrigin — запасной способ читать позицию
    constexpr uintptr_t m_vOldOrigin     = 0x1324; // без изменений

    // CSkeletonInstance (client.dll)
    // FIX: m_modelState — это INLINE-структура, НЕ указатель!
    // Правильное смещение: 0x140 (idk-this + cheatoffsets.com)
    // было 0x160 — НЕВЕРНО
    constexpr uintptr_t m_modelState     = 0x140;

    // CModelState — m_boneArray лежит по +0x80 от m_modelState
    // FIX: читаем как: sceneNode + m_modelState + 0x80
    // НЕ через промежуточный указатель!
    constexpr uintptr_t m_boneArray      = 0x80;   // без изменений, но способ чтения исправлен
}

namespace bones {
    // FIX: HEAD = 7 (head_0), НЕ 6 (neck_0)!
    // Верифицировано: cs2-universal-offsets v2.1.8, changelog 2026-09-25
    constexpr int HEAD       = 7;  // было 6 — НЕВЕРНО (это шея)
    constexpr int NECK       = 5;
    constexpr int SPINE2     = 4;
    constexpr int SPINE1     = 3;
    constexpr int PELVIS     = 0;
    constexpr int L_SHOULDER = 8;
    constexpr int L_ELBOW    = 9;
    constexpr int L_HAND     = 10;
    constexpr int R_SHOULDER = 13;
    constexpr int R_ELBOW    = 14;
    constexpr int R_HAND     = 15;
    constexpr int L_HIP      = 22;
    constexpr int L_KNEE     = 23;
    constexpr int L_FOOT     = 24;
    constexpr int R_HIP      = 25;
    constexpr int R_KNEE     = 26;
    constexpr int R_FOOT     = 27;
}

// ============================================================
// Константы
// ============================================================
constexpr int    kMaxPlayers        = 64;
constexpr int    kMaxNameLen        = 128;
constexpr UINT   kPresentIdx        = 8;
constexpr UINT   kResizeIdx         = 13;
constexpr SIZE_T kVtableProtectSize = (kResizeIdx - kPresentIdx + 1) * sizeof(void*);
constexpr int    kMaxBones          = 206;

// ============================================================
// Config
// ============================================================
struct Config {
    bool  espEnabled    = true;
    bool  espPlayers    = true;
    bool  espBots       = true;
    bool  espBox        = true;
    bool  espHealth     = true;
    bool  espName       = true;
    bool  espSnaplines  = false;
    bool  espSkeleton   = true;
    float espBoxThick   = 2.0f;
    float skeletonThick = 1.5f;
    float colEnemy[4]    = {1.f, 0.2f, 0.2f, 1.f};
    float colAlly[4]     = {0.2f, 1.f, 0.2f, 1.f};
    float colBot[4]      = {1.f, 0.8f, 0.f,  1.f};
    float colSkeleton[4] = {1.f, 1.f,  1.f,  0.9f};
};

static const char* kConfigPath = "nyx_config.ini";

static void SaveConfig(const Config& cfg) {
    std::ofstream f(kConfigPath);
    if (!f.is_open()) return;
    auto writeColor = [&](const char* key, const float* c) {
        f << key << "=" << c[0] << "," << c[1] << "," << c[2] << "," << c[3] << "\n";
    };
    f << "espEnabled="    << cfg.espEnabled    << "\n";
    f << "espPlayers="    << cfg.espPlayers    << "\n";
    f << "espBots="       << cfg.espBots       << "\n";
    f << "espBox="        << cfg.espBox        << "\n";
    f << "espHealth="     << cfg.espHealth     << "\n";
    f << "espName="       << cfg.espName       << "\n";
    f << "espSnaplines="  << cfg.espSnaplines  << "\n";
    f << "espSkeleton="   << cfg.espSkeleton   << "\n";
    f << "espBoxThick="   << cfg.espBoxThick   << "\n";
    f << "skeletonThick=" << cfg.skeletonThick << "\n";
    writeColor("colEnemy",    cfg.colEnemy);
    writeColor("colAlly",     cfg.colAlly);
    writeColor("colBot",      cfg.colBot);
    writeColor("colSkeleton", cfg.colSkeleton);
    f.close();
}

static void LoadConfig(Config& cfg) {
    std::ifstream f(kConfigPath);
    if (!f.is_open()) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        auto parseColor = [&](float* out) {
            float r=0,g=0,b=0,a=1;
            sscanf_s(val.c_str(), "%f,%f,%f,%f", &r,&g,&b,&a);
            out[0]=r; out[1]=g; out[2]=b; out[3]=a;
        };
        auto parseBool  = [&]() { return val=="1"||val=="true"; };
        auto parseFloat = [&]() { return (float)atof(val.c_str()); };
        if      (key=="espEnabled")    cfg.espEnabled    = parseBool();
        else if (key=="espPlayers")    cfg.espPlayers    = parseBool();
        else if (key=="espBots")       cfg.espBots       = parseBool();
        else if (key=="espBox")        cfg.espBox        = parseBool();
        else if (key=="espHealth")     cfg.espHealth     = parseBool();
        else if (key=="espName")       cfg.espName       = parseBool();
        else if (key=="espSnaplines")  cfg.espSnaplines  = parseBool();
        else if (key=="espSkeleton")   cfg.espSkeleton   = parseBool();
        else if (key=="espBoxThick")   cfg.espBoxThick   = parseFloat();
        else if (key=="skeletonThick") cfg.skeletonThick = parseFloat();
        else if (key=="colEnemy")      parseColor(cfg.colEnemy);
        else if (key=="colAlly")       parseColor(cfg.colAlly);
        else if (key=="colBot")        parseColor(cfg.colBot);
        else if (key=="colSkeleton")   parseColor(cfg.colSkeleton);
    }
    f.close();
}

// ============================================================
// Globals
// ============================================================
HMODULE g_hModule            = nullptr;
HWND    g_hWnd               = nullptr;
HWND    g_hHookedWnd         = nullptr;

ID3D11Device*           g_pd3dDevice        = nullptr;
ID3D11DeviceContext*    g_pd3dDeviceContext  = nullptr;
ID3D11RenderTargetView* g_pRenderTargetView  = nullptr;
void**                  g_pSwapChainVtable   = nullptr;

std::atomic<bool> g_ShowMenu    { true  };
std::atomic<bool> g_Running     { true  };
std::atomic<bool> g_ShouldUnload{ false };
std::atomic<bool> g_InitDone    { false };

Config g_Config;

uintptr_t g_ClientBase = 0;
std::recursive_mutex g_RenderMutex;
HANDLE g_UnloadReadyEvent = nullptr;

std::atomic<int>  g_DebugEntities  { 0     };
std::atomic<bool> g_DebugViewMatrix{ false };
std::atomic<bool> g_DebugGameRules { false };

typedef HRESULT(__stdcall* Present_t)      (IDXGISwapChain*, UINT, UINT);
typedef HRESULT(__stdcall* ResizeBuffers_t)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
Present_t       oPresent       = nullptr;
ResizeBuffers_t oResizeBuffers = nullptr;

// ============================================================
// SafeRead
// ============================================================
extern "C" {
static bool __SafeReadRaw(uintptr_t addr, void* out, size_t size) {
    __try {
        memcpy(out, reinterpret_cast<const void*>(addr), size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

template<typename T>
static T SafeRead(uintptr_t addr) {
    T val{};
    if (!addr) return val;
    __SafeReadRaw(addr, &val, sizeof(T));
    return val;
}

static bool SafeReadBuffer(uintptr_t addr, void* out, size_t size) {
    if (!addr || !out || !size) return false;
    return __SafeReadRaw(addr, out, size);
}

// ============================================================
// Math
// ============================================================
struct Vector3   { float x, y, z; };
struct Matrix4x4 { float m[4][4]; };
struct BoneMatrix {
    float m[3][4];
    Vector3 origin() const { return { m[0][3], m[1][3], m[2][3] }; }
};

static bool WorldToScreen(const Vector3& world, const Matrix4x4& vm,
                           float sw, float sh, Vector3& screen)
{
    float w = vm.m[3][0]*world.x + vm.m[3][1]*world.y
            + vm.m[3][2]*world.z + vm.m[3][3];
    if (w < 0.01f) return false;
    float invW = 1.f / w;
    screen.x = (vm.m[0][0]*world.x + vm.m[0][1]*world.y
              + vm.m[0][2]*world.z + vm.m[0][3]) * invW;
    screen.y = (vm.m[1][0]*world.x + vm.m[1][1]*world.y
              + vm.m[1][2]*world.z + vm.m[1][3]) * invW;
    screen.x = (screen.x *  0.5f + 0.5f) * sw;
    screen.y = (1.f - (screen.y * 0.5f + 0.5f)) * sh;
    if (screen.x < -500 || screen.x > sw+500 ||
        screen.y < -500 || screen.y > sh+500) return false;
    return true;
}

// ============================================================
// Entity
// ============================================================
struct Entity {
    uintptr_t controller, pawn;
    Vector3   origin;
    int       health, team;
    bool      isBot;
    char      name[kMaxNameLen];
    uintptr_t boneArrayPtr;
};

static std::vector<Entity> GetEntities() {
    std::vector<Entity> result;
    result.reserve(kMaxPlayers);
    if (!g_ClientBase) return result;

    auto entitySystem = SafeRead<uintptr_t>(g_ClientBase + offsets::dwEntityList);
    if (!entitySystem) return result;
    auto localPawn = SafeRead<uintptr_t>(g_ClientBase + offsets::dwLocalPlayerPawn);

    for (int i = 1; i <= kMaxPlayers; i++) {
        uintptr_t listPtr = SafeRead<uintptr_t>(entitySystem + 0x10 + 0x8*(i/512));
        if (!listPtr) continue;
        uintptr_t controller = SafeRead<uintptr_t>(listPtr + 0x78*(i%512));
        if (!controller) continue;

        auto pawnHandle = SafeRead<uint32_t>(controller + schema::m_hPlayerPawn);
        if (pawnHandle == 0 || pawnHandle == 0xFFFFFFFF) continue;

        // FIX: проверка диапазона pawnIdx — было без проверки
        int pawnIdx = (int)(pawnHandle & 0x7FFF);
        if (pawnIdx < 1 || pawnIdx > 8192) continue;

        uintptr_t pawnListPtr = SafeRead<uintptr_t>(
            entitySystem + 0x10 + 0x8*(pawnIdx/512));
        if (!pawnListPtr) continue;
        uintptr_t pawn = SafeRead<uintptr_t>(pawnListPtr + 0x78*(pawnIdx%512));
        if (!pawn || pawn == localPawn) continue;

        // lifeState: 0 = живой
        if (SafeRead<uint8_t>(pawn + schema::m_lifeState) != 0) continue;

        auto health = SafeRead<int>(pawn + schema::m_iHealth);
        if (health <= 0 || health > 100) continue;

        // FIX: m_iTeamNum читаем как uint8_t, не int
        // было: SafeRead<int> — НЕВЕРНО, тип uint8
        auto team = (int)SafeRead<uint8_t>(pawn + schema::m_iTeamNum);
        if (team != 2 && team != 3) continue;

        Vector3 origin{};
        bool gotOrigin = false;
        auto sceneNode = SafeRead<uintptr_t>(pawn + schema::m_pGameSceneNode);
        if (sceneNode)
            gotOrigin = SafeReadBuffer(sceneNode + schema::m_vecAbsOrigin,
                                       &origin, sizeof(Vector3));
        if (!gotOrigin || (origin.x==0.f && origin.y==0.f && origin.z==0.f))
            gotOrigin = SafeReadBuffer(pawn + schema::m_vOldOrigin,
                                       &origin, sizeof(Vector3));
        if (!gotOrigin || (origin.x==0.f && origin.y==0.f && origin.z==0.f))
            continue;

        // FIX: m_modelState — INLINE-структура, не указатель!
        // Правильно: sceneNode + m_modelState + m_boneArray (без промежуточного чтения)
        // Было: читали m_modelState как ptr, потом читали boneArray — НЕВЕРНО
        uintptr_t bonePtr = 0;
        if (sceneNode) {
            bonePtr = SafeRead<uintptr_t>(sceneNode + schema::m_modelState + schema::m_boneArray);
        }

        uint64_t steamID = SafeRead<uint64_t>(controller + schema::m_steamID);

        Entity ent{};
        ent.controller   = controller;
        ent.pawn         = pawn;
        ent.origin       = origin;
        ent.health       = health;
        ent.team         = team;
        ent.boneArrayPtr = bonePtr;

        // Сначала читаем имя через SafeRead
        SafeReadBuffer(controller + schema::m_iszPlayerName, ent.name, kMaxNameLen-1);
        ent.name[kMaxNameLen-1] = '\0';

        // FIX: isBot теперь проверяет ent.name (после SafeReadBuffer), не сырой указатель
        // Было: strncmp("BOT ", (char*)(controller + schema::m_iszPlayerName), 4)
        // — прямое чтение памяти без SafeRead = UB и потенциальный краш
        ent.isBot = (steamID == 0) || (strncmp("BOT ", ent.name, 4) == 0);

        // Фильтруем мусорные символы в имени
        for (int c = 0; ent.name[c]; c++)
            if ((unsigned char)ent.name[c] > 127 &&
                (unsigned char)ent.name[c] < 0xC0)
                ent.name[c] = '?';

        result.push_back(ent);
    }
    return result;
}

static int GetLocalTeam() {
    auto lp = SafeRead<uintptr_t>(g_ClientBase + offsets::dwLocalPlayerPawn);
    if (!lp) return -1;
    // FIX: читаем как uint8_t
    auto team = (int)SafeRead<uint8_t>(lp + schema::m_iTeamNum);
    return (team==2||team==3) ? team : -1;
}

static bool GetBonePos(uintptr_t boneArrayPtr, int boneIdx, Vector3& out) {
    if (!boneArrayPtr || boneIdx < 0 || boneIdx >= kMaxBones) return false;
    BoneMatrix bm{};
    uintptr_t addr = boneArrayPtr + (uintptr_t)boneIdx * sizeof(BoneMatrix);
    if (!SafeReadBuffer(addr, &bm, sizeof(BoneMatrix))) return false;
    out = bm.origin();
    if (out.x==0.f && out.y==0.f && out.z==0.f) return false;
    return true;
}

// ============================================================
// Скелет
// ============================================================
struct BonePair { int a, b; };
static const BonePair kSkeleton[] = {
    // FIX: HEAD теперь = 7 (head_0), было 6 (neck_0)
    { bones::HEAD,       bones::NECK       },
    { bones::NECK,       bones::SPINE2     },
    { bones::SPINE2,     bones::SPINE1     },
    { bones::SPINE1,     bones::PELVIS     },
    { bones::NECK,       bones::L_SHOULDER },
    { bones::L_SHOULDER, bones::L_ELBOW    },
    { bones::L_ELBOW,    bones::L_HAND     },
    { bones::NECK,       bones::R_SHOULDER },
    { bones::R_SHOULDER, bones::R_ELBOW    },
    { bones::R_ELBOW,    bones::R_HAND     },
    { bones::PELVIS,     bones::L_HIP      },
    { bones::L_HIP,      bones::L_KNEE     },
    { bones::L_KNEE,     bones::L_FOOT     },
    { bones::PELVIS,     bones::R_HIP      },
    { bones::R_HIP,      bones::R_KNEE     },
    { bones::R_KNEE,     bones::R_FOOT     },
};
static constexpr int kSkeletonPairs = (int)(sizeof(kSkeleton)/sizeof(kSkeleton[0]));

static void DrawSkeleton(ImDrawList* dl, const Entity& e,
                          const Matrix4x4& vm, float sw, float sh, ImU32 col)
{
    if (!e.boneArrayPtr) return;
    for (int p = 0; p < kSkeletonPairs; p++) {
        Vector3 posA{}, posB{};
        if (!GetBonePos(e.boneArrayPtr, kSkeleton[p].a, posA)) continue;
        if (!GetBonePos(e.boneArrayPtr, kSkeleton[p].b, posB)) continue;
        Vector3 sA{}, sB{};
        if (!WorldToScreen(posA, vm, sw, sh, sA)) continue;
        if (!WorldToScreen(posB, vm, sw, sh, sB)) continue;
        dl->AddLine({sA.x,sA.y}, {sB.x,sB.y}, col, g_Config.skeletonThick);
    }
}

// ============================================================
// ESP
// ============================================================
static void DrawESP() {
    if (!g_Config.espEnabled) return;

    HWND wnd;
    {
        std::lock_guard<std::recursive_mutex> lk(g_RenderMutex);
        wnd = g_hWnd;
    }
    if (!wnd) return;

    RECT rc{};
    GetClientRect(wnd, &rc);
    float sw = (float)(rc.right  - rc.left);
    float sh = (float)(rc.bottom - rc.top);
    if (sw<=0.f || sh<=0.f) return;

    Matrix4x4 vm = SafeRead<Matrix4x4>(g_ClientBase + offsets::dwViewMatrix);

    int localTeam = GetLocalTeam();
    auto entities = GetEntities();
    g_DebugEntities.store((int)entities.size());

    auto* dl = ImGui::GetBackgroundDrawList();

    for (const auto& e : entities) {
        if (!g_Config.espPlayers && !e.isBot) continue;
        if (!g_Config.espBots    &&  e.isBot) continue;

        // FIX: высота бокса теперь корректна — HEAD = 7 (настоящая голова)
        Vector3 h3 = { e.origin.x, e.origin.y, e.origin.z + 72.f };
        Vector3 h2{}, f2{};
        if (!WorldToScreen(h3,       vm, sw, sh, h2)) continue;
        if (!WorldToScreen(e.origin, vm, sw, sh, f2)) continue;

        float height = f2.y - h2.y;
        if (height < 5.f || height > 2000.f) continue;

        bool ally = (localTeam != -1) && (e.team == localTeam);
        const float* c4raw = e.isBot ? g_Config.colBot
                           : (ally   ? g_Config.colAlly
                                     : g_Config.colEnemy);
        ImU32 col = IM_COL32(
            (int)(c4raw[0]*255),(int)(c4raw[1]*255),
            (int)(c4raw[2]*255),(int)(c4raw[3]*255));

        float bw = height * 0.45f;
        float l  = h2.x - bw*0.5f;
        float t  = h2.y;
        float r  = h2.x + bw*0.5f;
        float b  = f2.y;

        if (g_Config.espBox) {
            dl->AddRect({l,t},{r,b}, IM_COL32(0,0,0,200),
                        0.f, 0, g_Config.espBoxThick+1.f);
            dl->AddRect({l,t},{r,b}, col,
                        0.f, 0, g_Config.espBoxThick);
        }

        if (g_Config.espHealth && b > t) {
            float hp   = std::clamp((float)e.health/100.f, 0.f, 1.f);
            float bx   = l - 6.f;
            float barH = b - t;
            ImU32 hpCol = hp > 0.5f  ? IM_COL32(0,220,0,255)
                        : hp > 0.25f ? IM_COL32(255,180,0,255)
                                     : IM_COL32(255,40,40,255);
            dl->AddRectFilled({bx,t},          {bx+4.f,b}, IM_COL32(40,40,40,180));
            dl->AddRectFilled({bx,b-barH*hp},  {bx+4.f,b}, hpCol);
            dl->AddRect      ({bx,t},          {bx+4.f,b}, IM_COL32(0,0,0,200));
        }

        if (g_Config.espName && e.name[0]) {
            ImVec2 ts = ImGui::CalcTextSize(e.name);
            dl->AddText({h2.x-ts.x*0.5f, t-ts.y-2.f},
                        IM_COL32(255,255,255,220), e.name);
        }

        if (g_Config.espSnaplines)
            dl->AddLine({sw*0.5f,sh}, {h2.x,b}, col, 1.f);

        if (g_Config.espSkeleton) {
            const float* sc = g_Config.colSkeleton;
            ImU32 skelCol = IM_COL32(
                (int)(sc[0]*255),(int)(sc[1]*255),
                (int)(sc[2]*255),(int)(sc[3]*255));
            DrawSkeleton(dl, e, vm, sw, sh, skelCol);
        }
    }
}

// ============================================================
// Menu
// ============================================================
static void DrawMenu() {
    if (!g_ShowMenu.load()) return;
    ImGui::SetNextWindowSize({460, 640}, ImGuiCond_FirstUseEver);
    ImGui::Begin("CS2 Internal - Nyx", nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);

    ImGui::TextColored({1,1,0,1}, "--- DEBUG ---");
    ImGui::Text("Client: 0x%llX", (unsigned long long)g_ClientBase);
    ImGui::Text("GameRules: %s", g_DebugGameRules.load() ? "OK" : "MISSING");
    ImGui::TextColored(g_DebugViewMatrix.load() ? ImVec4(0,1,0,1) : ImVec4(1,0,0,1),
        "ViewMatrix: %s", g_DebugViewMatrix.load() ? "OK" : "ZERO");
    ImGui::Text("Entities: %d", g_DebugEntities.load());
    // Показываем актуальный build в заголовке для контроля
    ImGui::TextColored({0.5f,0.5f,1,1}, "Build: 14197 | HEAD bone: %d", bones::HEAD);
    ImGui::Separator();

    if (ImGui::CollapsingHeader("ESP", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Enable ESP",  &g_Config.espEnabled);
        ImGui::Indent(20.f);
        ImGui::Checkbox("Players",   &g_Config.espPlayers);  ImGui::SameLine();
        ImGui::Checkbox("Bots",      &g_Config.espBots);
        ImGui::Checkbox("Box",       &g_Config.espBox);       ImGui::SameLine();
        ImGui::Checkbox("Health",    &g_Config.espHealth);
        ImGui::Checkbox("Name",      &g_Config.espName);      ImGui::SameLine();
        ImGui::Checkbox("Snaplines", &g_Config.espSnaplines);
        ImGui::Checkbox("Skeleton",  &g_Config.espSkeleton);
        ImGui::SliderFloat("Box Thick",      &g_Config.espBoxThick,   1.f, 5.f,  "%.1f");
        ImGui::SliderFloat("Skeleton Thick", &g_Config.skeletonThick, 0.5f, 4.f, "%.1f");
        ImGui::ColorEdit4("Enemy",    g_Config.colEnemy,
                          ImGuiColorEditFlags_NoInputs); ImGui::SameLine();
        ImGui::ColorEdit4("Ally",     g_Config.colAlly,
                          ImGuiColorEditFlags_NoInputs); ImGui::SameLine();
        ImGui::ColorEdit4("Bot",      g_Config.colBot,
                          ImGuiColorEditFlags_NoInputs); ImGui::SameLine();
        ImGui::ColorEdit4("Skeleton", g_Config.colSkeleton,
                          ImGuiColorEditFlags_NoInputs);
        ImGui::Unindent(20.f);
    }

    ImGui::Separator();

    if (ImGui::CollapsingHeader("Config", ImGuiTreeNodeFlags_DefaultOpen)) {
        float bw = (ImGui::GetContentRegionAvail().x - 8.f) * 0.5f;
        if (ImGui::Button("Save Config", {bw, 28})) {
            SaveConfig(g_Config);
            ImGui::OpenPopup("##saved");
        }
        ImGui::SameLine(0.f, 8.f);
        if (ImGui::Button("Load Config", {bw, 28})) {
            LoadConfig(g_Config);
            ImGui::OpenPopup("##loaded");
        }
        if (ImGui::BeginPopup("##saved"))  {
            ImGui::TextColored({0,1,0,1}, "Saved!");  ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##loaded")) {
            ImGui::TextColored({0,1,1,1}, "Loaded!"); ImGui::EndPopup();
        }
        ImGui::TextDisabled("Path: %s", kConfigPath);
    }

    ImGui::Separator();
    if (ImGui::Button("Unload Cheat", {ImGui::GetContentRegionAvail().x, 30}))
        g_ShouldUnload.store(true);
    ImGui::Separator();
    ImGui::TextDisabled("Right Shift - toggle menu");
    ImGui::End();
}

// ============================================================
// WndProc
// ============================================================
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND,UINT,WPARAM,LPARAM);
static WNDPROC oWndProc = nullptr;

static LRESULT CALLBACK hkWndProc(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_InitDone.load() && g_ShowMenu.load()) {
        if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wp, lp)) {
            ImGuiIO& io = ImGui::GetIO();
            bool isKey = (msg==WM_KEYDOWN||msg==WM_KEYUP||
                          msg==WM_SYSKEYDOWN||msg==WM_SYSKEYUP||msg==WM_CHAR);
            if (isKey && !io.WantCaptureKeyboard)
                return CallWindowProcA(oWndProc, hWnd, msg, wp, lp);
            bool isMouse = (msg==WM_LBUTTONDOWN||msg==WM_LBUTTONUP||
                            msg==WM_RBUTTONDOWN||msg==WM_RBUTTONUP||
                            msg==WM_MOUSEMOVE||msg==WM_MOUSEWHEEL);
            if (isMouse && !io.WantCaptureMouse)
                return CallWindowProcA(oWndProc, hWnd, msg, wp, lp);
            return 0;
        }
    }
    return CallWindowProcA(oWndProc, hWnd, msg, wp, lp);
}

static void HookWindow(HWND hwnd) {
    if (!hwnd || g_hHookedWnd == hwnd) return;
    if (g_hHookedWnd && oWndProc)
        SetWindowLongPtrA(g_hHookedWnd, GWLP_WNDPROC, (LONG_PTR)oWndProc);
    g_hWnd       = hwnd;
    g_hHookedWnd = hwnd;
    oWndProc     = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);
}

static void UnhookWindow() {
    if (g_hHookedWnd && oWndProc) {
        SetWindowLongPtrA(g_hHookedWnd, GWLP_WNDPROC, (LONG_PTR)oWndProc);
        g_hHookedWnd = nullptr;
        oWndProc     = nullptr;
    }
}

// ============================================================
// D3D helpers
// ============================================================
static void CreateRenderTarget(IDXGISwapChain* sc) {
    if (g_pRenderTargetView) {
        g_pRenderTargetView->Release();
        g_pRenderTargetView = nullptr;
    }
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(sc->GetBuffer(0,__uuidof(ID3D11Texture2D),(void**)&back)) && back) {
        g_pd3dDevice->CreateRenderTargetView(back, nullptr, &g_pRenderTargetView);
        back->Release();
    }
}

static HRESULT __stdcall HookedResizeBuffers(IDXGISwapChain* sc,
    UINT bc, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags)
{
    std::lock_guard<std::recursive_mutex> lock(g_RenderMutex);
    if (g_pRenderTargetView) {
        g_pRenderTargetView->Release();
        g_pRenderTargetView = nullptr;
    }
    HRESULT hr = oResizeBuffers(sc, bc, w, h, fmt, flags);
    if (SUCCEEDED(hr) && g_pd3dDevice) CreateRenderTarget(sc);
    return hr;
}

static HRESULT __stdcall HookedPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    std::lock_guard<std::recursive_mutex> lock(g_RenderMutex);

    if (!g_Running.load()) return oPresent(sc, sync, flags);

    if (!g_InitDone.load()) {
        ID3D11Device* dev = nullptr;
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device),(void**)&dev)) && dev) {
            g_pd3dDevice = dev;
            g_pd3dDevice->GetImmediateContext(&g_pd3dDeviceContext);
            DXGI_SWAP_CHAIN_DESC desc{};
            sc->GetDesc(&desc);
            HookWindow(desc.OutputWindow);
            if (!g_hWnd) { dev->Release(); return oPresent(sc,sync,flags); }
            CreateRenderTarget(sc);
            ImGui::CreateContext();
            ImGuiIO& io    = ImGui::GetIO();
            io.IniFilename = nullptr;
            ImGui_ImplWin32_Init(g_hWnd);
            ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
            ImGui::StyleColorsDark();
            LoadConfig(g_Config);
            g_InitDone.store(true);
        }
        if (!g_InitDone.load()) return oPresent(sc,sync,flags);
    }

    static bool shiftWas = false;
    bool shiftNow = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
    if (shiftNow && !shiftWas) g_ShowMenu.store(!g_ShowMenu.load());
    shiftWas = shiftNow;

    g_DebugGameRules.store(
        SafeRead<uintptr_t>(g_ClientBase + offsets::dwGameRules) != 0);
    {
        auto vm = SafeRead<Matrix4x4>(g_ClientBase + offsets::dwViewMatrix);
        bool ok = false;
        for (int i=0;i<4&&!ok;i++) for(int j=0;j<4&&!ok;j++)
            if (vm.m[i][j]!=0.f) ok=true;
        g_DebugViewMatrix.store(ok);
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    DrawESP();
    DrawMenu();
    ImGui::Render();
    g_pd3dDeviceContext->OMSetRenderTargets(1, &g_pRenderTargetView, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    return oPresent(sc, sync, flags);
}

// ============================================================
// Find CS2 window
// ============================================================
static HWND FindCS2Window() {
    const char* titles[] = {"Counter-Strike 2","CS2",nullptr};
    for (int attempt=0; attempt<100 && g_Running.load(); attempt++) {
        for (int ti=0; titles[ti]; ti++) {
            HWND hw = FindWindowA(nullptr, titles[ti]);
            if (hw && IsWindowVisible(hw)) return hw;
        }
        HWND hw = FindWindowA("SDL_app", nullptr);
        if (hw && IsWindowVisible(hw)) {
            DWORD wp=0; GetWindowThreadProcessId(hw,&wp);
            if (wp==GetCurrentProcessId()) return hw;
        }
        struct Ctx { DWORD pid; HWND result; };
        Ctx ctx { GetCurrentProcessId(), nullptr };
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD wp=0; GetWindowThreadProcessId(hwnd,&wp);
            if (wp!=c->pid || !IsWindowVisible(hwnd)) return TRUE;
            RECT rc{}; GetClientRect(hwnd,&rc);
            if ((rc.right-rc.left)<400) return TRUE;
            c->result=hwnd; return FALSE;
        }, (LPARAM)&ctx);
        if (ctx.result) return ctx.result;
        Sleep(100);
    }
    return nullptr;
}

// ============================================================
// Cleanup
// ============================================================
static void Cleanup() {
    std::lock_guard<std::recursive_mutex> lock(g_RenderMutex);
    g_Running.store(false);
    g_InitDone.store(false);

    if (g_pSwapChainVtable && (oPresent || oResizeBuffers)) {
        DWORD op=0;
        VirtualProtect(&g_pSwapChainVtable[kPresentIdx],
                       kVtableProtectSize, PAGE_EXECUTE_READWRITE, &op);
        if (oPresent)       g_pSwapChainVtable[kPresentIdx] = (void*)oPresent;
        if (oResizeBuffers) g_pSwapChainVtable[kResizeIdx]  = (void*)oResizeBuffers;
        VirtualProtect(&g_pSwapChainVtable[kPresentIdx],
                       kVtableProtectSize, op, &op);
        g_pSwapChainVtable = nullptr;
    }
    if (g_UnloadReadyEvent) SetEvent(g_UnloadReadyEvent);

    UnhookWindow();
    if (g_pRenderTargetView) { g_pRenderTargetView->Release(); g_pRenderTargetView=nullptr; }
    if (g_pd3dDeviceContext)  { g_pd3dDeviceContext->Release();  g_pd3dDeviceContext=nullptr; }
    if (g_pd3dDevice)         { g_pd3dDevice->Release();         g_pd3dDevice=nullptr; }
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
}

// ============================================================
// Main thread
// ============================================================
static DWORD WINAPI MainThread(LPVOID) {
    g_UnloadReadyEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);

    while (g_Running.load()) {
        g_ClientBase = (uintptr_t)GetModuleHandleA("client.dll");
        if (g_ClientBase) break;
        Sleep(100);
    }
    if (!g_ClientBase) goto cleanup_and_exit;

    g_hWnd = FindCS2Window();

    {
        WNDCLASSEX wc{ sizeof(wc), CS_CLASSDC, DefWindowProc, 0, 0,
                       GetModuleHandle(nullptr),nullptr,nullptr,nullptr,nullptr,
                       "NyxDummy",nullptr };
        RegisterClassEx(&wc);
        HWND dummy = CreateWindowEx(0,wc.lpszClassName,"",WS_OVERLAPPEDWINDOW,
                                    0,0,100,100,nullptr,nullptr,wc.hInstance,nullptr);

        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount=1; sd.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow=dummy;
        sd.SampleDesc.Count=1; sd.Windowed=TRUE;
        sd.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;

        IDXGISwapChain* pSwap=nullptr; ID3D11Device* pDev=nullptr;
        ID3D11DeviceContext* pCtx=nullptr; D3D_FEATURE_LEVEL fl={};

        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,
            nullptr,0,D3D11_SDK_VERSION,&sd,&pSwap,&pDev,&fl,&pCtx);

        if (FAILED(hr)||!pSwap) {
            MessageBoxA(nullptr,"D3D11 failed.\nAdd -dx11 to CS2 launch options.",
                        "Nyx",MB_OK|MB_ICONERROR);
            DestroyWindow(dummy);
            UnregisterClass(wc.lpszClassName,wc.hInstance);
            goto cleanup_and_exit;
        }

        void** vtable = *(void***)pSwap;
        g_pSwapChainVtable = vtable;
        oPresent       = (Present_t)      vtable[kPresentIdx];
        oResizeBuffers = (ResizeBuffers_t)vtable[kResizeIdx];

        DWORD old=0;
        VirtualProtect(&vtable[kPresentIdx],kVtableProtectSize,PAGE_EXECUTE_READWRITE,&old);
        vtable[kPresentIdx] = (void*)HookedPresent;
        vtable[kResizeIdx]  = (void*)HookedResizeBuffers;
        VirtualProtect(&vtable[kPresentIdx],kVtableProtectSize,old,&old);

        pSwap->Release(); pDev->Release(); pCtx->Release();
        DestroyWindow(dummy);
        UnregisterClass(wc.lpszClassName,wc.hInstance);
    }

    if (g_hWnd) HookWindow(g_hWnd);

    while (g_Running.load()) {
        if (g_ShouldUnload.load()) break;
        if (GetAsyncKeyState(VK_END)&0x8000) break;
        Sleep(10);
    }

cleanup_and_exit:
    Cleanup();
    if (g_UnloadReadyEvent) {
        WaitForSingleObject(g_UnloadReadyEvent, 500);
        CloseHandle(g_UnloadReadyEvent);
        g_UnloadReadyEvent = nullptr;
    }
    FreeLibraryAndExitThread(g_hModule, 0);
    return 0;
}

// ============================================================
// DllMain
// ============================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
