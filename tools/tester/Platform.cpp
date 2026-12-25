// Camada de plataforma do Palco (ver Platform.h). Windows: Win32/COM. Mac: CoreFoundation + osascript.
// Outros Unix: caminhos XDG e zenity (sem garantia; o alvo é Windows e Mac).
#include "Platform.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace {
std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}
bool envFlag(const char* name) {
    const char* v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}
}  // namespace

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "Normaliz.lib")

namespace {
HWND g_owner = nullptr;

std::wstring wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string narrow(const wchar_t* w) {
    const int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(len > 0 ? len - 1 : 0), '\0');
    if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len, nullptr, nullptr);
    return s;
}

// Janela de arquivo/pasta do Windows (IFileDialog). Precisa de COM na thread que chama.
std::string runDialog(bool save, bool folder, const std::string& title, const std::string& filterName,
                      const std::vector<std::string>& exts, const std::string& defName) {
    std::string result;
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        opts |= FOS_FORCEFILESYSTEM;
        if (folder) opts |= FOS_PICKFOLDERS;
        else opts |= save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST;
        dlg->SetOptions(opts);
        std::wstring spec, name = wide(filterName);
        if (!folder && !exts.empty()) {
            for (const auto& e : exts) spec += (spec.empty() ? L"*." : L";*.") + wide(e);
            const COMDLG_FILTERSPEC types[] = {{name.c_str(), spec.c_str()}};
            dlg->SetFileTypes(1, types);
            dlg->SetDefaultExtension(wide(exts.front()).c_str());
        }
        dlg->SetTitle(wide(title).c_str());
        if (save && !defName.empty()) dlg->SetFileName(wide(defName).c_str());
        if (g_owner) SetForegroundWindow(g_owner);  // a janela de escolha aparece na frente
        if (SUCCEEDED(dlg->Show(g_owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    result = narrow(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    if (SUCCEEDED(hrInit)) CoUninitialize();
    return result;
}

wchar_t g_crashDir[MAX_PATH] = {};

LONG WINAPI onCrash(EXCEPTION_POINTERS* ep) {
    if (!g_crashDir[0]) return EXCEPTION_CONTINUE_SEARCH;
    SHCreateDirectoryExW(nullptr, g_crashDir, nullptr);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t base[MAX_PATH];
    swprintf_s(base, L"%s\\falha-%04d%02d%02d-%02d%02d%02d", g_crashDir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    wchar_t dmp[MAX_PATH], txt[MAX_PATH], flag[MAX_PATH];
    swprintf_s(dmp, L"%s.dmp", base);
    swprintf_s(txt, L"%s.txt", base);
    swprintf_s(flag, L"%s\\ultima-falha.txt", g_crashDir);
    HANDLE f = CreateFileW(dmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mi{GetCurrentThreadId(), ep, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, MiniDumpWithThreadInfo, &mi, nullptr, nullptr);
        CloseHandle(f);
    }
    const ULONG_PTR addr = ep && ep->ExceptionRecord ? ULONG_PTR(ep->ExceptionRecord->ExceptionAddress) : 0;
    const ULONG_PTR rva = addr - ULONG_PTR(GetModuleHandleW(nullptr));
    char line[256];
    const int n = sprintf_s(line, "Palco fechou inesperadamente.\r\ncodigo 0x%08lX, endereco +0x%llX (palco_tester.exe), thread %lu\r\n",
                            ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0, (unsigned long long)rva, GetCurrentThreadId());
    for (const wchar_t* p : {txt, flag}) {
        HANDLE t = CreateFileW(p, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (t != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(t, line, DWORD(n > 0 ? n : 0), &w, nullptr);
            CloseHandle(t);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace

namespace platform {

std::string exeDir() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return u8(fs::path(exe).parent_path());
}

std::string resourceDir() { return exeDir(); }

std::string documentsDir() {
    // %USERPROFILE%\Documents (mesma regra de sempre; não usar SHGetKnownFolderPath: o Documentos real pode estar no OneDrive)
    wchar_t buf[1024];
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, 1024);
    if (n > 0 && n < 1024) return u8(fs::path(std::wstring(buf, n)) / "Documents");
    return exeDir();
}

std::string dataDir() {
    std::error_code ec;
    if (const char* v = std::getenv("PALCO_DADOS"); v && *v) {
        fs::create_directories(fs::u8path(v), ec);
        return v;
    }
    const fs::path exe = fs::u8path(exeDir());
    if (fs::exists(exe / "palco-instalado.txt", ec)) {
        const fs::path d = fs::u8path(documentsDir()) / "Palco";
        fs::create_directories(d, ec);
        return u8(d);
    }
    return u8(exe);
}

void setOwnerWindow(void* h) { g_owner = HWND(h); }

std::string pickFolder(const std::string& title) { return runDialog(false, true, title, "", {}, ""); }

std::string pickFile(const std::string& title, const std::string& filterName, const std::vector<std::string>& exts) {
    return runDialog(false, false, title, filterName, exts, "");
}

std::string saveFile(const std::string& title, const std::string& filterName, const std::string& ext, const std::string& defName) {
    return runDialog(true, false, title, filterName, {ext}, defName);
}

void openPath(const std::string& path) { ShellExecuteW(nullptr, L"open", wide(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

void openSoundSettings() { ShellExecuteW(nullptr, L"open", L"ms-settings:sound", nullptr, nullptr, SW_SHOWNORMAL); }

std::string toNfc(const std::string& s) {
    if (s.empty()) return s;
    const std::wstring w = wide(s);
    const int wl = int(w.size());
    int nl = NormalizeString(NormalizationC, w.data(), wl, nullptr, 0);
    if (nl <= 0) return s;
    std::wstring o(size_t(nl), L'\0');
    nl = NormalizeString(NormalizationC, w.data(), wl, o.data(), nl);
    if (nl <= 0) return s;
    o.resize(size_t(nl));
    return narrow(o.c_str());
}

std::string systemFont(const char* file) {
    if (envFlag("PALCO_FONTES_EMBUTIDAS")) return "";
    wchar_t win[MAX_PATH];
    const UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    const fs::path p = (n ? fs::path(win) : fs::path(L"C:\\Windows")) / "Fonts" / fs::u8path(file);
    std::error_code ec;
    return fs::exists(p, ec) ? u8(p) : std::string();
}

void installCrashHandler(const std::string& crashDir) {
    if (!crashDir.empty()) wcsncpy_s(g_crashDir, wide(crashDir).c_str(), _TRUNCATE);  // "" = só reinstala o filtro
    SetUnhandledExceptionFilter(onCrash);
}

// Contagem falada (Windows): um script do PowerShell com System.Speech (vem com o Windows) grava
// os números. O script é gravado em UTF-8 com BOM (o PowerShell 5.1 lê assim os acentos do caminho).
bool synthesizeCountVoice(const std::string& folder, std::string& voiceName, std::string& error) {
    std::error_code ec;
    const fs::path dir = fs::u8path(folder);
    fs::create_directories(dir, ec);
    std::string q;  // caminho entre aspas simples do PowerShell (' vira '')
    for (char c : folder) q += c == '\'' ? std::string("''") : std::string(1, c);
    const std::string ps = std::string("\xEF\xBB\xBF") +
        "$ErrorActionPreference = 'Stop'\r\n"
        "Add-Type -AssemblyName System.Speech\r\n"
        "$dir = '" + q + "'\r\n"
        "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer\r\n"
        "$v = $s.GetInstalledVoices() | Where-Object { $_.Enabled -and $_.VoiceInfo.Culture.Name -like 'pt*' } |\r\n"
        "     Sort-Object { if ($_.VoiceInfo.Culture.Name -eq 'pt-BR') { 0 } else { 1 } } | Select-Object -First 1\r\n"
        "if ($v) { $s.SelectVoice($v.VoiceInfo.Name) }\r\n"
        "$s.Rate = 2\r\n"
        "$fmt = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(48000, "
        "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono)\r\n"
        "for ($i = 1; $i -le 12; $i++) {\r\n"
        "  $s.SetOutputToWaveFile((Join-Path $dir ('' + $i + '.wav')), $fmt)\r\n"
        "  $s.Speak('' + $i)\r\n"
        "}\r\n"
        "$s.SetOutputToNull()\r\n"
        "[IO.File]::WriteAllText((Join-Path $dir 'voz.txt'), $s.Voice.Name, (New-Object System.Text.UTF8Encoding($false)))\r\n"
        "$s.Dispose()\r\n";
    const fs::path script = dir / "gerar-voz.ps1";
    {
        FILE* f = _wfopen(script.c_str(), L"wb");
        if (!f) {
            error = "não consegui gravar na pasta da contagem";
            return false;
        }
        std::fwrite(ps.data(), 1, ps.size(), f);
        std::fclose(f);
    }
    std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    bool ok = false;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 60000) == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            error = "a voz do Windows demorou demais";
        } else {
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            ok = code == 0;
            if (!ok) error = "a voz do Windows não respondeu";
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        error = "não consegui abrir o PowerShell";
    }
    fs::remove(script, ec);
    ok = ok && fs::exists(dir / "1.wav", ec);
    if (ok) {
        if (FILE* f = _wfopen((dir / "voz.txt").c_str(), L"rb")) {
            char buf[256] = {};
            const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
            std::fclose(f);
            voiceName.assign(buf, n);
        }
    }
    return ok;
}

}  // namespace platform

#else  // ---------------------------------------------------------------- Mac e outros Unix

#include <unistd.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#endif

namespace {
// Aspas simples para o shell: 'abc' (com ' -> '\'').
std::string shq(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}
// Executa um comando e devolve a saída (sem a quebra de linha final).
std::string run(const std::string& cmd) {
    std::string out;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
        pclose(p);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}
std::string home() {
    const char* h = std::getenv("HOME");
    return h && *h ? h : "/tmp";
}
#ifdef __APPLE__
// Texto entre aspas para o AppleScript.
std::string asq(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\';
        r += c;
    }
    return r + "\"";
}
std::string osascript(const std::string& script) { return run("/usr/bin/osascript -e " + shq(script) + " 2>/dev/null"); }
#endif
}  // namespace

namespace platform {

std::string exeDir() {
#ifdef __APPLE__
    char buf[4096];
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) {
        std::error_code ec;
        const fs::path p = fs::canonical(fs::path(buf), ec);
        return u8((ec ? fs::path(buf) : p).parent_path());
    }
#else
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return u8(p.parent_path());
#endif
    return ".";
}

std::string resourceDir() {
#ifdef __APPLE__
    if (CFBundleRef b = CFBundleGetMainBundle()) {
        if (CFURLRef url = CFBundleCopyResourcesDirectoryURL(b)) {
            char buf[4096];
            const bool ok = CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8*>(buf), sizeof buf);
            CFRelease(url);
            std::error_code ec;
            // fora de um .app o CoreFoundation devolve a própria pasta do executável
            if (ok && fs::exists(fs::path(buf) / "fonts", ec)) return buf;
        }
    }
#endif
    return exeDir();
}

std::string documentsDir() { return home() + "/Documents"; }

std::string dataDir() {
    std::error_code ec;
    if (const char* v = std::getenv("PALCO_DADOS"); v && *v) {
        fs::create_directories(fs::u8path(v), ec);
        return v;
    }
#ifdef __APPLE__
    const std::string d = home() + "/Library/Application Support/Palco";
#else
    const char* x = std::getenv("XDG_DATA_HOME");
    const std::string d = (x && *x ? std::string(x) : home() + "/.local/share") + "/Palco";
#endif
    fs::create_directories(fs::u8path(d), ec);
    return d;
}

void setOwnerWindow(void*) {}

#ifdef __APPLE__
bool pickFolderNative(const std::string& title, std::string& out);  // PlatformMac.mm
#endif

std::string pickFolder(const std::string& title) {
#ifdef __APPLE__
    {
        std::string nat;
        if (pickFolderNative(title, nat)) return nat;  // false = a thread principal não atendeu: usa o osascript
    }
    std::string r = osascript("POSIX path of (choose folder with prompt " + asq(title) + ")");
#else
    std::string r = run("zenity --file-selection --directory --title=" + shq(title) + " 2>/dev/null");
#endif
    while (r.size() > 1 && r.back() == '/') r.pop_back();
    return r;
}

std::string pickFile(const std::string& title, const std::string& filterName, const std::vector<std::string>& exts) {
#ifdef __APPLE__
    (void)filterName;
    std::string types;
    for (const auto& e : exts) types += (types.empty() ? "" : ", ") + asq(e);
    const std::string of = types.empty() ? "" : " of type {" + types + "}";
    return osascript("POSIX path of (choose file with prompt " + asq(title) + of + ")");
#else
    std::string filter;
    for (const auto& e : exts) filter += " *." + e;
    return run("zenity --file-selection --title=" + shq(title) +
               (filter.empty() ? "" : " --file-filter=" + shq(filterName + " |" + filter)) + " 2>/dev/null");
#endif
}

std::string saveFile(const std::string& title, const std::string& filterName, const std::string& ext, const std::string& defName) {
    (void)filterName;
    const std::string def = defName.empty() ? std::string() : defName + "." + ext;
#ifdef __APPLE__
    return osascript("POSIX path of (choose file name with prompt " + asq(title) + (def.empty() ? "" : " default name " + asq(def)) + ")");
#else
    return run("zenity --file-selection --save --confirm-overwrite --title=" + shq(title) +
               (def.empty() ? "" : " --filename=" + shq(def)) + " 2>/dev/null");
#endif
}

void openPath(const std::string& path) {
#ifdef __APPLE__
    std::system(("/usr/bin/open " + shq(path) + " &").c_str());
#else
    std::system(("xdg-open " + shq(path) + " >/dev/null 2>&1 &").c_str());
#endif
}

void openSoundSettings() {
#ifdef __APPLE__
    std::system("/usr/bin/open 'x-apple.systempreferences:com.apple.preference.sound' &");
#endif
}

std::string toNfc(const std::string& s) {
#ifdef __APPLE__
    if (s.empty()) return s;
    CFStringRef in = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(s.data()), CFIndex(s.size()), kCFStringEncodingUTF8, false);
    if (!in) return s;
    CFMutableStringRef m = CFStringCreateMutableCopy(nullptr, 0, in);
    CFRelease(in);
    if (!m) return s;
    CFStringNormalize(m, kCFStringNormalizationFormC);
    const CFIndex len = CFStringGetLength(m);
    CFIndex bytes = 0;
    CFStringGetBytes(m, CFRangeMake(0, len), kCFStringEncodingUTF8, 0, false, nullptr, 0, &bytes);
    std::string r(size_t(bytes), '\0');
    CFStringGetBytes(m, CFRangeMake(0, len), kCFStringEncodingUTF8, 0, false, reinterpret_cast<UInt8*>(r.data()), bytes, nullptr);
    CFRelease(m);
    return r;
#else
    return s;
#endif
}

std::string systemFont(const char*) { return ""; }  // no Mac a interface usa as fontes que vêm no bundle

void installCrashHandler(const std::string&) {}

// Contagem falada (Mac: `say`, que vem com o macOS; Linux: espeak-ng, se estiver instalado).
bool synthesizeCountVoice(const std::string& folder, std::string& voiceName, std::string& error) {
    std::error_code ec;
    const fs::path dir = fs::u8path(folder);
    fs::create_directories(dir, ec);
    voiceName.clear();
#ifdef __APPLE__
    // "Luciana             pt_BR    # Olá, meu nome é Luciana." -> Luciana (pt_BR primeiro, depois pt_PT)
    const std::string list = run("/usr/bin/say -v '?' 2>/dev/null");
    for (const char* loc : {" pt_BR", " pt_PT"}) {
        size_t a = 0;
        while (voiceName.empty() && a < list.size()) {
            size_t b = list.find('\n', a);
            if (b == std::string::npos) b = list.size();
            const std::string line = list.substr(a, b - a);
            const size_t p = line.find(loc);
            if (p != std::string::npos && line.find('#') > p) {
                std::string n = line.substr(0, p);
                while (!n.empty() && n.back() == ' ') n.pop_back();
                voiceName = n;
            }
            a = b + 1;
        }
        if (!voiceName.empty()) break;
    }
    for (int i = 1; i <= 12; ++i) {
        const std::string out = u8(dir / (std::to_string(i) + ".wav"));
        run("/usr/bin/say " + (voiceName.empty() ? std::string() : "-v " + shq(voiceName) + " ") +
            "-r 200 --file-format=WAVE --data-format=LEI16@48000 -o " + shq(out) + " " + std::to_string(i) + " 2>/dev/null");
    }
    if (voiceName.empty()) voiceName = "voz padrão do Mac";
#else
    for (int i = 1; i <= 12; ++i) {
        const std::string out = u8(dir / (std::to_string(i) + ".wav"));
        run("espeak-ng -v pt-br -w " + shq(out) + " " + std::to_string(i) + " 2>/dev/null");
    }
    voiceName = "espeak-ng";
#endif
    if (!fs::exists(dir / "1.wav", ec)) {
        error = "a voz do computador não respondeu";
        return false;
    }
    if (FILE* f = std::fopen(u8(dir / "voz.txt").c_str(), "wb")) {
        std::fwrite(voiceName.data(), 1, voiceName.size(), f);
        std::fclose(f);
    }
    return true;
}

}  // namespace platform

#endif

namespace platform {
std::string bundledFont(const char* file) {
    std::error_code ec;
    for (const fs::path& base : {fs::u8path(resourceDir()) / "fonts", fs::u8path(exeDir()) / "fonts"}) {
        const fs::path p = base / fs::u8path(file);
        if (fs::exists(p, ec)) return u8(p);
    }
    return "";
}
}  // namespace platform
