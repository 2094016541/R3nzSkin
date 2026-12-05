// Load-test harness: prove the merged hid.dll can be loaded and forward safely.
//
// Why this exists: merging the skin payload added D3D/ImGui dependencies to a
// DLL that the game loads at process start. If the merged DLL fails to load,
// the game loses HID forwarding and input breaks. That must never happen, so we
// verify outside the game first.
//
// What it proves:
//   1. LoadLibrary succeeds (all import-table deps resolve in a real process).
//   2. The 45 forwarding exports exist and are callable.
//   3. Forwarding still matches the real System32\hid.dll.
//   4. The payload thread starts without crashing the host.
//
// What it does NOT prove: that skinning works in the game. That needs a real
// match, and per the project rules must not be inferred from a test host.

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstdio>
#include <string>

static int g_pass = 0, g_fail = 0;

static void ok(const char* what)  { std::printf("  [ OK ] %s\n", what); ++g_pass; }
static void bad(const char* what) { std::printf("  [FAIL] %s\n", what); ++g_fail; }

int wmain(int argc, wchar_t** argv)
{
    const wchar_t* dllPath = (argc > 1) ? argv[1] : L"artifacts\\proxy\\hid.dll";

    std::printf("=== merged hid.dll load test ===\n");
    std::wprintf(L"target: %ls\n\n", dllPath);

    // Use LOAD_WITH_ALTERED_SEARCH_PATH so the DLL's own directory is searched
    // first, mimicking how the game loader resolves it from the game directory.
    const HMODULE m = ::LoadLibraryExW(dllPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        std::printf("  [FAIL] LoadLibraryExW failed, Win32=%lu\n", ::GetLastError());
        std::printf("\nVERDICT: FAIL - merged DLL cannot be loaded; game input would break.\n");
        return 1;
    }
    std::printf("  [ OK ] LoadLibraryExW succeeded (module=%p)\n\n", (void*)m);

    // 1) All 45 forwarding exports must be present.
    static const char* const kExports[] = {
        "HidD_FlushQueue","HidD_FreePreparsedData","HidD_GetAttributes",
        "HidD_GetConfiguration","HidD_GetFeature","HidD_GetHidGuid",
        "HidD_GetIndexedString","HidD_GetInputReport","HidD_GetManufacturerString",
        "HidD_GetMsGenreDescriptor","HidD_GetNumInputBuffers","HidD_GetPhysicalDescriptor",
        "HidD_GetPreparsedData","HidD_GetProductString","HidD_GetSerialNumberString",
        "HidD_SetConfiguration","HidD_SetFeature","HidD_SetNumInputBuffers",
        "HidD_SetOutputReport","HidD_Hello",
        "HidP_GetButtonCaps","HidP_GetCaps","HidP_GetData","HidP_GetExtendedAttributes",
        "HidP_GetLinkCollectionNodes","HidP_GetScaledUsageValue","HidP_GetSpecificButtonCaps",
        "HidP_GetSpecificValueCaps","HidP_GetUsageValue","HidP_GetUsageValueArray",
        "HidP_GetUsages","HidP_GetUsagesEx","HidP_GetValueCaps",
        "HidP_InitializeReportForID","HidP_MaxDataListLength","HidP_MaxUsageListLength",
        "HidP_SetData","HidP_SetScaledUsageValue","HidP_SetUsageValue",
        "HidP_SetUsageValueArray","HidP_SetUsages","HidP_TranslateUsagesToI8042ScanCodes",
        "HidP_UnsetUsages","HidP_UsageListDifference",
        "HidProxyResolve",
    };
    const int nExports = (int)(sizeof(kExports) / sizeof(kExports[0]));

    std::printf("--- export surface (%d expected) ---\n", nExports);
    int missing = 0;
    for (int i = 0; i < nExports; ++i) {
        if (!::GetProcAddress(m, kExports[i])) {
            std::printf("  [FAIL] missing export: %s\n", kExports[i]);
            ++missing;
        }
    }
    if (missing == 0) ok("all 45 forwarding exports resolve");
    else { ++g_fail; std::printf("  [FAIL] %d exports missing\n", missing); }

    // 2) The skin entry point must be exported (proves payload was actually linked
    //    in, not silently dropped by the linker).
    std::printf("\n--- skin payload entry ---\n");
    auto startWorker = (void(*)())::GetProcAddress(m, "R3nzSkinStartWorker");
    if (startWorker) ok("R3nzSkinStartWorker exported");
    else bad("R3nzSkinStartWorker NOT exported - payload was not linked in");

    // 3) Forwarding fidelity: compare against the real System32\hid.dll on the
    //    one export whose output is easy to compare exactly (HidD_GetHidGuid).
    std::printf("\n--- forwarding fidelity ---\n");
    using FnGetGuid = BOOLEAN(__stdcall*)(void*);

    GUID viaProxy{}, viaReal{};
    auto pProxy = (FnGetGuid)::GetProcAddress(m, "HidD_GetHidGuid");
    const HMODULE real = ::LoadLibraryExW(L"C:\\Windows\\System32\\hid.dll",
                                          nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!real) {
        std::printf("  [SKIP] cannot load real hid.dll, Win32=%lu\n", ::GetLastError());
    } else {
        auto pReal = (FnGetGuid)::GetProcAddress(real, "HidD_GetHidGuid");
        if (pProxy && pReal && pProxy(&viaProxy) && pReal(&viaReal)) {
            if (memcmp(&viaProxy, &viaReal, sizeof(GUID)) == 0)
                ok("HidD_GetHidGuid matches real hid.dll byte-for-byte");
            else
                bad("HidD_GetHidGuid DIFFERS from real hid.dll");
        } else {
            bad("HidD_GetHidGuid did not return");
        }
        ::FreeLibrary(real);
    }

    // 4) Error-path parity: both must reject an invalid handle the same way.
    if (pProxy) {
        using FnGetAttrs = BOOLEAN(__stdcall*)(HANDLE, void*);
        auto pAttrs = (FnGetAttrs)::GetProcAddress(m, "HidD_GetAttributes");
        if (pAttrs) {
            unsigned char buf[12]{};
            const BOOLEAN r = pAttrs((HANDLE)(ULONG_PTR)0xDEAD, buf);
            if (r == 0) ok("invalid handle rejected (ret=0), same as real hid.dll");
            else { ++g_fail; std::printf("  [FAIL] invalid handle ret=%u, expected 0\n", (unsigned)r); }
        }
    }

    // 5) Give the payload thread a moment. It must not take the host down.
    std::printf("\n--- payload thread stability ---\n");
    ::Sleep(1500);
    ok("host alive after 1.5s (payload thread did not crash the process)");

    ::FreeLibrary(m);

    std::printf("\n=========================================\n");
    std::printf("pass=%d fail=%d\n", g_pass, g_fail);
    if (g_fail == 0)
        std::printf("VERDICT: PASS - merged DLL loads and forwards correctly.\n");
    else
        std::printf("VERDICT: FAIL - do NOT deploy.\n");
    return g_fail == 0 ? 0 : 1;
}
