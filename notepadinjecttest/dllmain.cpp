#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>

#include "MinHook.h"

using mono_thread_attach_fn = void* (*)(void* domain);
using mono_get_root_domain_fn = void* (*)();
using mono_domain_assembly_open_fn = void* (*)(void* domain, const char* filename);
using mono_assembly_get_image_fn = void* (*)(void* assembly);
using mono_image_get_name_fn = const char* (*)(void* image);
using mono_class_from_name_fn = void* (*)(void* image, const char* ns, const char* name);
using mono_class_get_method_from_name_fn = void* (*)(void* klass, const char* name, int param_count);
using mono_runtime_invoke_fn = void* (*)(void* method, void* obj, void** params, void** exc);
using mono_compile_method_fn = void* (*)(void* method);
using mono_assembly_foreach_fn = void (*)(void (*func)(void*, void*), void* user_data);
using mono_string_to_utf8_fn = char* (*)(void* str);
using mono_string_new_fn = void* (*)(void* domain, const char* text);

static void* g_domain = nullptr;
static char  g_fakeManagedPath[1024];
static char  g_modPath[1024];

static mono_get_root_domain_fn            p_get_root_domain = nullptr;
static mono_domain_assembly_open_fn       p_domain_assembly_open = nullptr;
static mono_assembly_get_image_fn         p_assembly_get_image = nullptr;
static mono_image_get_name_fn             p_image_get_name = nullptr;
static mono_class_from_name_fn            p_class_from_name = nullptr;
static mono_class_get_method_from_name_fn p_class_get_method = nullptr;
static mono_runtime_invoke_fn             p_runtime_invoke = nullptr;
static mono_compile_method_fn             p_compile_method = nullptr;
static mono_assembly_foreach_fn           p_assembly_foreach = nullptr;
static mono_string_to_utf8_fn             p_string_to_utf8 = nullptr;
static mono_string_new_fn                 p_string_new = nullptr;

static void* (*g_origGetLocation)(void*) = nullptr;

static void Log(const char* fmt, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    const char* paths[] = {
        "C:\\Users\\VBS\\Desktop\\MonoBridge.log",
        "MonoBridge.log"
    };
    for (const char* p : paths)
    {
        HANDLE h = CreateFileA(p, FILE_APPEND_DATA, FILE_SHARE_READ,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            SetFilePointer(h, 0, nullptr, FILE_END);
            DWORD written = 0;
            WriteFile(h, buf, (DWORD)strlen(buf), &written, nullptr);
            CloseHandle(h);
            return;
        }
    }
    OutputDebugStringA(buf);
}

static bool BuildManagedPath(const wchar_t* fileName, char* out, size_t outSize)
{
    wchar_t exePathW[MAX_PATH];
    DWORD len = GetModuleFileNameW(nullptr, exePathW, MAX_PATH);
    if (len == 0 || len == MAX_PATH)
    {
        Log("[path] GetModuleFileNameW failed (%lu)\r\n", GetLastError());
        return false;
    }

    wchar_t* lastSlash = wcsrchr(exePathW, L'\\');
    if (!lastSlash) return false;

    wchar_t exeNameW[MAX_PATH];
    wcscpy_s(exeNameW, MAX_PATH, lastSlash + 1);
    wchar_t* dot = wcsrchr(exeNameW, L'.');
    if (dot) *dot = L'\0';
    *lastSlash = L'\0';

    wchar_t pathW[MAX_PATH];
    int n = _snwprintf_s(pathW, MAX_PATH, _TRUNCATE,
        L"%ls\\%ls_Data\\Managed\\%ls", exePathW, exeNameW, fileName);
    if (n < 0) return false;

    int bytes = WideCharToMultiByte(CP_UTF8, 0, pathW, -1, out, (int)outSize, nullptr, nullptr);
    return bytes > 0;
}

struct FindAsmCtx { const char* want; void* result; };
static void FindAsmCallback(void* assembly, void* userData)
{
    FindAsmCtx* ctx = (FindAsmCtx*)userData;
    if (ctx->result) return;
    void* image = p_assembly_get_image(assembly);
    if (!image) return;
    const char* name = p_image_get_name ? p_image_get_name(image) : nullptr;
    if (name && strcmp(name, ctx->want) == 0)
        ctx->result = assembly;
}

static void* FindLoadedAssembly(const char* name)
{
    if (!p_assembly_foreach || !p_assembly_get_image || !p_image_get_name) return nullptr;
    FindAsmCtx ctx = { name, nullptr };
    p_assembly_foreach(FindAsmCallback, &ctx);
    return ctx.result;
}

static void* __fastcall HookedGetLocation(void* self)
{
    void* result = g_origGetLocation(self);
    if (result && p_string_to_utf8)
    {
        char* utf8 = p_string_to_utf8(result);
        if (utf8 && strstr(utf8, "monotest"))
        {
            Log("[loc] get_Location(%p) -> fake %s\r\n", self, g_fakeManagedPath);
            return p_string_new(g_domain, g_fakeManagedPath);
        }
    }
    return result;
}

static void LoadTestMod()
{
    Log("[mod] LoadTestMod starting, thread=%lu\r\n", GetCurrentThreadId());

    void* assembly = p_domain_assembly_open(g_domain, g_modPath);
    if (!assembly) { Log("[mod] FAIL: mono_domain_assembly_open null\r\n"); return; }
    Log("[mod] assembly=%p\r\n", assembly);

    void* image = p_assembly_get_image(assembly);
    if (!image) { Log("[mod] image null\r\n"); return; }

    void* klass = p_class_from_name(image, "TestMod", "Bootstrap");
    if (!klass) { Log("[mod] Bootstrap not found\r\n"); return; }

    void* method = p_class_get_method(klass, "Init", 0);
    if (!method) { Log("[mod] Init not found\r\n"); return; }

    void* exc = nullptr;
    p_runtime_invoke(method, nullptr, nullptr, &exc);
    if (exc) { Log("[mod] Init threw exc=%p\r\n", exc); return; }

    Log("[mod] Bootstrap.Init invoked\r\n");
}

static void InjectRoute()
{
    Log("[route] starting\r\n");

    HMODULE hMono = nullptr;
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 30000)
    {
        hMono = GetModuleHandleA("mono-2.0-bdwgc.dll");
        if (hMono) break;
        Sleep(200);
    }
    if (!hMono) { Log("[route] mono not loaded\r\n"); return; }
    Log("[route] mono=%p\r\n", hMono);

    p_get_root_domain = (mono_get_root_domain_fn)GetProcAddress(hMono, "mono_get_root_domain");
    p_domain_assembly_open = (mono_domain_assembly_open_fn)GetProcAddress(hMono, "mono_domain_assembly_open");
    p_assembly_get_image = (mono_assembly_get_image_fn)GetProcAddress(hMono, "mono_assembly_get_image");
    p_image_get_name = (mono_image_get_name_fn)GetProcAddress(hMono, "mono_image_get_name");
    p_class_from_name = (mono_class_from_name_fn)GetProcAddress(hMono, "mono_class_from_name");
    p_class_get_method = (mono_class_get_method_from_name_fn)GetProcAddress(hMono, "mono_class_get_method_from_name");
    p_runtime_invoke = (mono_runtime_invoke_fn)GetProcAddress(hMono, "mono_runtime_invoke");
    p_compile_method = (mono_compile_method_fn)GetProcAddress(hMono, "mono_compile_method");
    p_assembly_foreach = (mono_assembly_foreach_fn)GetProcAddress(hMono, "mono_assembly_foreach");
    p_string_to_utf8 = (mono_string_to_utf8_fn)GetProcAddress(hMono, "mono_string_to_utf8");
    p_string_new = (mono_string_new_fn)GetProcAddress(hMono, "mono_string_new");

    if (!p_get_root_domain || !p_domain_assembly_open || !p_assembly_get_image ||
        !p_class_from_name || !p_class_get_method || !p_runtime_invoke ||
        !p_compile_method || !p_assembly_foreach || !p_string_new || !p_string_to_utf8)
    {
        Log("[route] missing exports\r\n");
        return;
    }

    g_domain = p_get_root_domain();
    if (!g_domain) { Log("[route] domain null\r\n"); return; }

    auto attach = (mono_thread_attach_fn)GetProcAddress(hMono, "mono_thread_attach");
    if (attach) attach(g_domain);

    if (!BuildManagedPath(L"UnityEngine.CoreModule.dll", g_fakeManagedPath, sizeof(g_fakeManagedPath)))
    {
        Log("[route] fake path build failed\r\n"); return;
    }

    strcpy_s(g_modPath, sizeof(g_modPath), "C:\\Users\\VBS\\Desktop\\monotest.dll");
    Log("[route] fake=%s\r\n", g_fakeManagedPath);
    Log("[route] mod=%s\r\n", g_modPath);

    if (MH_Initialize() != MH_OK) { Log("[route] MinHook init failed\r\n"); return; }

    // Hook RuntimeAssembly.get_Location
    void* mscorlib = FindLoadedAssembly("mscorlib");
    if (!mscorlib) mscorlib = FindLoadedAssembly("System.Runtime");
    if (!mscorlib) { Log("[route] mscorlib not found\r\n"); return; }

    void* mscorlibImg = p_assembly_get_image(mscorlib);
    void* runtimeAsmCls = p_class_from_name(mscorlibImg, "System.Reflection", "RuntimeAssembly");
    if (!runtimeAsmCls) { Log("[route] RuntimeAssembly class not found\r\n"); return; }

    void* locMethod = p_class_get_method(runtimeAsmCls, "get_Location", 0);
    if (!locMethod) locMethod = p_class_get_method(runtimeAsmCls, "get_location", 0);
    if (!locMethod) { Log("[route] get_Location method not found\r\n"); return; }

    void* locCode = p_compile_method(locMethod);
    Log("[route] get_Location method=%p code=%p\r\n", locMethod, locCode);
    if (!locCode) { Log("[route] get_Location code null\r\n"); return; }

    if (MH_CreateHook(locCode, (LPVOID)HookedGetLocation, (LPVOID*)&g_origGetLocation) == MH_OK &&
        MH_EnableHook(locCode) == MH_OK)
        Log("[route] hooked get_Location @ %p\r\n", locCode);
    else
        Log("[route] failed to hook get_Location\r\n");

    LoadTestMod();

    Log("[route] done\r\n");
}

static DWORD WINAPI WorkerThread(LPVOID)
{
    InjectRoute();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}