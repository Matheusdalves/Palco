// Saída ASIO: ver AsioHost.h.
//
// O ASIO é uma interface COM. As declarações abaixo seguem só a ordem dos métodos e o formato
// das estruturas do protocolo (o que o driver espera receber); nada vem do SDK da Steinberg.
// Só em 64 bits: no Windows x86 os métodos usam thiscall, que o Palco não precisa suportar.
#include "palco/AsioHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(_WIN32) && defined(_WIN64)
#define PALCO_ASIO 1
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#include <windows.h>
#endif

namespace palco::asio {

// ---------------- Conversão (todas as plataformas: os testes rodam em qualquer uma) ----------------

bool sampleTypeSupported(long type) { return sampleTypeBytes(type) > 0; }

int sampleTypeBytes(long type) {
    switch (type) {
        case Int16LSB: return 2;
        case Int24LSB: return 3;
        case Int32LSB:
        case Float32LSB:
        case Int32LSB16:
        case Int32LSB18:
        case Int32LSB20:
        case Int32LSB24: return 4;
        case Float64LSB: return 8;
        default: return 0;
    }
}

const char* sampleTypeName(long type) {
    switch (type) {
        case Int16LSB: return "16 bits";
        case Int24LSB: return "24 bits";
        case Int32LSB: return "32 bits";
        case Float32LSB: return "float";
        case Float64LSB: return "float 64";
        case Int32LSB16: return "16 bits (em 32)";
        case Int32LSB18: return "18 bits (em 32)";
        case Int32LSB20: return "20 bits (em 32)";
        case Int32LSB24: return "24 bits (em 32)";
        default: return "?";
    }
}

namespace {
inline float clip(float v) { return v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v); }
// Inteiro com `bits` bits (com sinal), arredondado e sem estourar.
inline int32_t toInt(float v, int bits) {
    const double scale = double((int64_t(1) << (bits - 1)) - 1);
    return int32_t(std::lround(double(clip(v)) * scale));
}
}  // namespace

bool writeChannel(const float* src, int stride, int frames, void* dst, long type) {
    if (!src || !dst || frames <= 0 || stride <= 0) return sampleTypeSupported(type);
    auto* out = static_cast<unsigned char*>(dst);
    switch (type) {
        case Float32LSB: {
            for (int i = 0; i < frames; ++i) {
                const float v = clip(src[size_t(i) * size_t(stride)]);
                std::memcpy(out + size_t(i) * 4, &v, 4);
            }
            return true;
        }
        case Float64LSB: {
            for (int i = 0; i < frames; ++i) {
                const double v = clip(src[size_t(i) * size_t(stride)]);
                std::memcpy(out + size_t(i) * 8, &v, 8);
            }
            return true;
        }
        case Int16LSB: {
            for (int i = 0; i < frames; ++i) {
                const int16_t v = int16_t(toInt(src[size_t(i) * size_t(stride)], 16));
                std::memcpy(out + size_t(i) * 2, &v, 2);
            }
            return true;
        }
        case Int24LSB: {
            for (int i = 0; i < frames; ++i) {
                const int32_t v = toInt(src[size_t(i) * size_t(stride)], 24);
                unsigned char* p = out + size_t(i) * 3;
                p[0] = static_cast<unsigned char>(v & 0xff);
                p[1] = static_cast<unsigned char>((v >> 8) & 0xff);
                p[2] = static_cast<unsigned char>((v >> 16) & 0xff);
            }
            return true;
        }
        case Int32LSB:
        case Int32LSB16:
        case Int32LSB18:
        case Int32LSB20:
        case Int32LSB24: {
            const int bits = type == Int32LSB16 ? 16 : type == Int32LSB18 ? 18 : type == Int32LSB20 ? 20 : type == Int32LSB24 ? 24 : 32;
            for (int i = 0; i < frames; ++i) {
                const int32_t v = toInt(src[size_t(i) * size_t(stride)], bits);  // alinhado à direita (LSB)
                std::memcpy(out + size_t(i) * 4, &v, 4);
            }
            return true;
        }
        default: return false;
    }
}

#if PALCO_ASIO

// ---------------- Interface COM do ASIO ----------------

namespace {
using AsioBool = long;
using AsioError = long;
constexpr AsioError kOk = 0;
constexpr AsioError kSuccess = 0x3f4847a0;
inline bool ok(AsioError e) { return e == kOk || e == kSuccess; }

struct AsioSamples { unsigned long hi, lo; };
struct AsioTimeStamp { unsigned long hi, lo; };
struct AsioClockSource { long index, associatedChannel, associatedGroup; AsioBool isCurrentSource; char name[32]; };
struct AsioChannelInfo { long channel; AsioBool isInput; AsioBool isActive; long channelGroup; long type; char name[32]; };
struct AsioBufferInfo { AsioBool isInput; long channelNum; void* buffers[2]; };
struct AsioCallbacks {
    void (*bufferSwitch)(long doubleBufferIndex, AsioBool directProcess);
    void (*sampleRateDidChange)(double sRate);
    long (*asioMessage)(long selector, long value, void* message, double* opt);
    void* (*bufferSwitchTimeInfo)(void* params, long doubleBufferIndex, AsioBool directProcess);
};

struct IAsio : public IUnknown {
    virtual AsioBool init(void* sysHandle) = 0;
    virtual void getDriverName(char* name) = 0;
    virtual long getDriverVersion() = 0;
    virtual void getErrorMessage(char* string) = 0;
    virtual AsioError start() = 0;
    virtual AsioError stop() = 0;
    virtual AsioError getChannels(long* numInputChannels, long* numOutputChannels) = 0;
    virtual AsioError getLatencies(long* inputLatency, long* outputLatency) = 0;
    virtual AsioError getBufferSize(long* minSize, long* maxSize, long* preferredSize, long* granularity) = 0;
    virtual AsioError canSampleRate(double sampleRate) = 0;
    virtual AsioError getSampleRate(double* sampleRate) = 0;
    virtual AsioError setSampleRate(double sampleRate) = 0;
    virtual AsioError getClockSources(AsioClockSource* clocks, long* numSources) = 0;
    virtual AsioError setClockSource(long reference) = 0;
    virtual AsioError getSamplePosition(AsioSamples* sPos, AsioTimeStamp* tStamp) = 0;
    virtual AsioError getChannelInfo(AsioChannelInfo* info) = 0;
    virtual AsioError createBuffers(AsioBufferInfo* bufferInfos, long numChannels, long bufferSize, AsioCallbacks* callbacks) = 0;
    virtual AsioError disposeBuffers() = 0;
    virtual AsioError controlPanel() = 0;
    virtual AsioError future(long selector, void* opt) = 0;
    virtual AsioError outputReady() = 0;
};

// Mensagens do driver para o programa (asioMessage)
enum : long {
    kSelectorSupported = 1,
    kEngineVersion = 2,
    kResetRequest = 3,
    kBufferSizeChange = 4,
    kResyncRequest = 5,
    kLatenciesChanged = 6,
    kSupportsTimeInfo = 7,
};

Host* g_host = nullptr;  // o ASIO não passa ponteiro de usuário nos callbacks: um driver por vez

std::string narrow(const wchar_t* w) {
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(std::max(0, n - 1)), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(std::max(0, n - 1)), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
std::string driverError(IAsio* d) {
    char msg[128] = {};
    d->getErrorMessage(msg);
    msg[sizeof msg - 1] = 0;
    return msg;
}
}  // namespace

bool supported() { return true; }

std::vector<DriverInfo> listDrivers() {
    std::vector<DriverInfo> out;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ | KEY_WOW64_64KEY, &root) != ERROR_SUCCESS) return out;
    for (DWORD i = 0;; ++i) {
        wchar_t sub[256];
        DWORD subLen = 256;
        if (RegEnumKeyExW(root, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY k = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) continue;
        wchar_t clsid[64] = {};
        DWORD sz = sizeof clsid, type = 0;
        if (RegQueryValueExW(k, L"CLSID", nullptr, &type, reinterpret_cast<BYTE*>(clsid), &sz) == ERROR_SUCCESS && type == REG_SZ) {
            clsid[63] = 0;
            CLSID test{};
            if (CLSIDFromString(clsid, &test) == NOERROR) {
                // o driver tem de estar registrado no COM desta arquitetura (64 bits)
                wchar_t path[300];
                std::swprintf(path, 300, L"CLSID\\%ls\\InprocServer32", clsid);
                HKEY inproc = nullptr;
                if (RegOpenKeyExW(HKEY_CLASSES_ROOT, path, 0, KEY_READ | KEY_WOW64_64KEY, &inproc) == ERROR_SUCCESS) {
                    RegCloseKey(inproc);
                    out.push_back({narrow(sub), narrow(clsid)});
                }
            }
        }
        RegCloseKey(k);
    }
    RegCloseKey(root);
    std::sort(out.begin(), out.end(), [](const DriverInfo& a, const DriverInfo& b) { return a.name < b.name; });
    return out;
}

Host::~Host() { close(); }

bool Host::open(const std::string& clsid, double sampleRate, int wantBuffer, int maxOutputs, RenderFn fn, void* user,
                void* windowHandle, std::string& err) {
    close();
    if (g_host) {
        err = "Já existe um driver ASIO aberto no Palco.";
        return false;
    }
    CLSID id{};
    const std::wstring w = widen(clsid);
    if (CLSIDFromString(w.c_str(), &id) != NOERROR) {
        err = "Driver ASIO com identificação inválida.";
        return false;
    }
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // já inicializado na thread da interface: só conta a referência
    comInit_ = SUCCEEDED(hrCom);
    IAsio* d = nullptr;
    // Convenção do ASIO: o CLSID do driver também é o identificador da interface.
    if (FAILED(CoCreateInstance(id, nullptr, CLSCTX_INPROC_SERVER, id, reinterpret_cast<void**>(&d))) || !d) {
        err = "Não consegui carregar o driver ASIO (ele está instalado para 64 bits?).";
        close();
        return false;
    }
    drv_ = d;
    g_host = this;
    auto fail = [&](const std::string& what) {
        std::string m = driverError(d);
        err = what + (m.empty() ? "" : " (" + m + ")");
        close();
        return false;
    };
    if (!d->init(windowHandle ? windowHandle : GetActiveWindow())) {
        std::string m = driverError(d);
        err = "O driver ASIO não iniciou" + (m.empty() ? std::string(".") : ": " + m) + " A interface está conectada? Outro programa está usando o ASIO?";
        close();
        return false;
    }
    char nm[64] = {};
    d->getDriverName(nm);
    nm[sizeof nm - 1] = 0;
    name_ = nm;
    long nIn = 0, nOut = 0;
    if (!ok(d->getChannels(&nIn, &nOut)) || nOut <= 0) return fail("O driver ASIO não informou saídas.");
    driverOutputs_ = int(nOut);
    outputs_ = std::clamp(int(nOut), 1, std::max(1, maxOutputs));
    // Taxa: o motor do Palco roda em 48 kHz.
    double cur = 0;
    d->getSampleRate(&cur);
    if (cur != sampleRate) {
        if (!ok(d->canSampleRate(sampleRate))) return fail("A interface não aceita " + std::to_string(int(sampleRate)) + " Hz no ASIO.");
        if (!ok(d->setSampleRate(sampleRate))) return fail("Não consegui mudar a interface para " + std::to_string(int(sampleRate)) + " Hz.");
        d->getSampleRate(&cur);
    }
    rate_ = cur > 0 ? cur : sampleRate;
    // Buffer: o mais perto do pedido entre os que o driver aceita.
    long mn = 0, mx = 0, pref = 0, gran = 0;
    if (!ok(d->getBufferSize(&mn, &mx, &pref, &gran)) || pref <= 0) return fail("O driver ASIO não informou o tamanho do buffer.");
    long best = pref;
    if (wantBuffer > 0 && mx >= mn && mn > 0) {
        auto consider = [&](long v) {
            if (v >= mn && v <= mx && std::labs(v - wantBuffer) < std::labs(best - wantBuffer)) best = v;
        };
        if (gran == -1) {
            for (long v = 1; v <= mx; v *= 2) consider(v);
        } else if (gran > 0) {
            const long k = std::lround(double(wantBuffer - mn) / double(gran));
            for (long j = std::max(0L, k - 1); j <= k + 1; ++j) consider(mn + j * gran);
        }
        consider(mn);
        consider(mx);
    }
    buffer_ = int(best);
    // Formato de cada saída
    types_.assign(size_t(outputs_), 0);
    for (int c = 0; c < outputs_; ++c) {
        AsioChannelInfo ci{};
        ci.channel = c;
        ci.isInput = 0;
        if (!ok(d->getChannelInfo(&ci))) return fail("O driver ASIO não informou o formato da saída " + std::to_string(c + 1) + ".");
        if (!sampleTypeSupported(ci.type))
            return fail(std::string("Formato de áudio do driver não suportado pelo Palco (tipo ") + std::to_string(ci.type) + ").");
        types_[size_t(c)] = ci.type;
    }
    type_ = types_[0];
    // Buffers duplos de cada saída
    std::vector<AsioBufferInfo> infos(static_cast<size_t>(outputs_));
    for (int c = 0; c < outputs_; ++c) infos[size_t(c)] = AsioBufferInfo{0, c, {nullptr, nullptr}};
    static AsioCallbacks cbs{&Host::cbBufferSwitch, &Host::cbRateChanged, &Host::cbMessage, &Host::cbBufferSwitchTimeInfo};
    fn_ = fn;
    user_ = user;
    scratch_.assign(size_t(buffer_) * size_t(outputs_), 0.0f);
    if (!ok(d->createBuffers(infos.data(), long(outputs_), long(buffer_), &cbs))) return fail("O driver ASIO recusou o buffer de " + std::to_string(buffer_) + ".");
    buffersCreated_ = true;
    bufs_.assign(size_t(outputs_) * 2, nullptr);
    for (int c = 0; c < outputs_; ++c) {
        bufs_[size_t(c) * 2] = infos[size_t(c)].buffers[0];
        bufs_[size_t(c) * 2 + 1] = infos[size_t(c)].buffers[1];
        // começa em silêncio
        for (int h = 0; h < 2; ++h)
            if (infos[size_t(c)].buffers[h]) std::memset(infos[size_t(c)].buffers[h], 0, size_t(buffer_) * size_t(sampleTypeBytes(types_[size_t(c)])));
    }
    long inLat = 0, outLat = 0;
    if (ok(d->getLatencies(&inLat, &outLat))) latency_ = int(outLat);
    outputReady_ = ok(d->outputReady());
    open_ = true;
    reset_ = false;
    if (!ok(d->start())) return fail("O driver ASIO não começou a tocar.");
    started_ = true;
    return true;
}

void Host::close() {
    auto* d = static_cast<IAsio*>(drv_);
    if (d) {
        if (started_) d->stop();
        if (buffersCreated_) d->disposeBuffers();
        d->Release();
    }
    if (comInit_) CoUninitialize();  // par do CoInitializeEx do open
    comInit_ = false;
    drv_ = nullptr;
    started_ = false;
    buffersCreated_ = false;
    open_ = false;
    if (g_host == this) g_host = nullptr;
    bufs_.clear();
    types_.clear();
}

void Host::controlPanel() {
    if (auto* d = static_cast<IAsio*>(drv_)) d->controlPanel();
}

void Host::process(long index) {
    if (!open_ || index < 0 || index > 1) return;
    const int n = buffer_, ch = outputs_;
    float* buf = scratch_.data();
    if (fn_) fn_(user_, buf, n, ch);
    else std::fill(scratch_.begin(), scratch_.end(), 0.0f);
    for (int c = 0; c < ch; ++c)
        if (void* dst = bufs_[size_t(c) * 2 + size_t(index)]) writeChannel(buf + c, ch, n, dst, types_[size_t(c)]);
    if (outputReady_) static_cast<IAsio*>(drv_)->outputReady();
}

void Host::cbBufferSwitch(long index, long) {
    if (g_host) g_host->process(index);
}
void Host::cbRateChanged(double) {
    if (g_host) g_host->reset_ = true;
}
long Host::cbMessage(long selector, long value, void*, double*) {
    switch (selector) {
        case kSelectorSupported:
            return value == kEngineVersion || value == kResetRequest || value == kBufferSizeChange || value == kResyncRequest ||
                           value == kLatenciesChanged
                       ? 1
                       : 0;
        case kEngineVersion: return 2;
        case kResetRequest:
        case kBufferSizeChange:  // mudou no painel do driver: reabre com o tamanho novo
            if (g_host) g_host->reset_ = true;
            return 1;
        case kResyncRequest:
        case kLatenciesChanged: return 1;
        case kSupportsTimeInfo: return 0;  // o Palco usa só bufferSwitch
        default: return 0;
    }
}
void* Host::cbBufferSwitchTimeInfo(void* params, long index, long) {  // alguns drivers chamam este mesmo assim
    if (g_host) g_host->process(index);
    return params;
}

#else  // sem ASIO (Mac, Linux, Windows 32 bits)

bool supported() { return false; }
std::vector<DriverInfo> listDrivers() { return {}; }
Host::~Host() { close(); }
bool Host::open(const std::string&, double, int, int, RenderFn, void*, void*, std::string& err) {
    err = "ASIO só existe no Windows (64 bits).";
    return false;
}
void Host::close() { open_ = false; }
void Host::controlPanel() {}
void Host::process(long) {}
void Host::cbBufferSwitch(long, long) {}
void Host::cbRateChanged(double) {}
long Host::cbMessage(long, long, void*, double*) { return 0; }
void* Host::cbBufferSwitchTimeInfo(void* p, long, long) { return p; }

#endif

}  // namespace palco::asio
