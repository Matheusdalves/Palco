// Camada de plataforma no iPad/iPhone e no Android: sem shell, sem janelas de arquivo próprias.
// As pastas e as janelas do sistema vêm do app (setMobileHooks), escrito em main_ios.mm ou main_android.cpp.
#include "Platform.h"

#include <filesystem>
#include <mutex>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace fs = std::filesystem;

namespace {
std::mutex g_mu;
platform::MobileHooks g_hooks;

platform::MobileHooks hooks() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_hooks;
}
std::string ensureDir(const std::string& d) {
    std::error_code ec;
    if (!d.empty()) fs::create_directories(fs::u8path(d), ec);
    return d;
}
}  // namespace

namespace platform {

void setMobileHooks(MobileHooks h) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_hooks = std::move(h);
}

std::string exeDir() { return hooks().resourceDir; }
std::string resourceDir() { return hooks().resourceDir; }
std::string documentsDir() { return ensureDir(hooks().documentsDir); }

std::string dataDir() {
    if (const char* v = std::getenv("PALCO_DADOS"); v && *v) return ensureDir(v);
    return ensureDir(hooks().dataDir);
}

void setOwnerWindow(void*) {}

std::string pickFolder(const std::string& title) {
    const auto h = hooks();
    return h.pickFolder ? h.pickFolder(title) : std::string();
}

std::string pickFile(const std::string& title, const std::string&, const std::vector<std::string>& exts) {
    const auto h = hooks();
    return h.pickFile ? h.pickFile(title, exts) : std::string();
}

// Exportar: grava em Documentos do app (aparece no app Arquivos / no gerenciador de arquivos).
std::string saveFile(const std::string&, const std::string&, const std::string& ext, const std::string& defName) {
    std::string name = defName.empty() ? std::string("Palco") : defName;
    const std::string dotExt = "." + ext;
    if (name.size() < dotExt.size() || name.compare(name.size() - dotExt.size(), dotExt.size(), dotExt) != 0) name += dotExt;
    return (fs::u8path(documentsDir()) / fs::u8path(name)).u8string();
}

void openPath(const std::string&) {}       // não há "abrir no Finder" no celular
void openSoundSettings() {}

std::string toNfc(const std::string& s) {
#ifdef __APPLE__
    CFStringRef in = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(s.data()), CFIndex(s.size()), kCFStringEncodingUTF8, false);
    if (!in) return s;
    CFMutableStringRef m = CFStringCreateMutableCopy(nullptr, 0, in);
    CFRelease(in);
    if (!m) return s;
    CFStringNormalize(m, kCFStringNormalizationFormC);
    const CFIndex len = CFStringGetLength(m);
    CFIndex bytes = 0;
    CFStringGetBytes(m, CFRangeMake(0, len), kCFStringEncodingUTF8, 0, false, nullptr, 0, &bytes);
    std::string out(size_t(bytes), '\0');
    CFStringGetBytes(m, CFRangeMake(0, len), kCFStringEncodingUTF8, 0, false, reinterpret_cast<UInt8*>(out.data()), bytes, nullptr);
    CFRelease(m);
    return out;
#else
    return s;  // Android: os nomes já chegam compostos (o Import também corrige NFD)
#endif
}

std::string systemFont(const char*) { return ""; }  // usa as fontes que vêm com o app
void installCrashHandler(const std::string&) {}

std::string bundledFont(const char* file) {
    std::error_code ec;
    const fs::path p = fs::u8path(resourceDir()) / "fonts" / fs::u8path(file);
    return fs::exists(p, ec) ? p.u8string() : std::string();
}

}  // namespace platform
