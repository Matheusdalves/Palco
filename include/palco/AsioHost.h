#pragma once
// Saída ASIO (Windows, 64 bits): fala direto com o driver da interface, sem passar pelo
// WASAPI. Interface própria do Palco para o COM do ASIO (não usa o SDK da Steinberg).
// Fora do Windows tudo aqui existe, mas a lista de drivers vem vazia e open() falha.
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace palco::asio {

struct DriverInfo {
    std::string name;   // nome do registro (HKLM\SOFTWARE\ASIO\<nome>)
    std::string clsid;  // "{...}"
};

// Há ASIO neste build? (Windows 64 bits)
bool supported();
// Drivers ASIO instalados (leitura do registro; não carrega nenhum driver).
std::vector<DriverInfo> listDrivers();

// Tipos de amostra do ASIO (valores do protocolo) que o Palco sabe escrever.
enum SampleType : long {
    Int16LSB = 16,
    Int24LSB = 17,
    Int32LSB = 18,
    Float32LSB = 19,
    Float64LSB = 20,
    Int32LSB16 = 24,
    Int32LSB18 = 25,
    Int32LSB20 = 26,
    Int32LSB24 = 27,
};
bool sampleTypeSupported(long type);
const char* sampleTypeName(long type);
int sampleTypeBytes(long type);
// Converte um canal de um buffer intercalado (float, `stride` canais) para o formato do driver.
// Valores fora de [-1, 1] são cortados. Devolve false para tipo desconhecido (escreve nada).
bool writeChannel(const float* src, int stride, int frames, void* dst, long type);

// Chamado na thread do driver: preencher `frames` quadros intercalados de `channels` canais.
using RenderFn = void (*)(void* user, float* interleaved, int frames, int channels);

class Host {
public:
    Host() = default;
    ~Host();
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // Abre o driver, ajusta a taxa (precisa aceitar `sampleRate`) e o buffer (o mais perto de
    // `wantBuffer` que o driver aceitar), cria os buffers de até `maxOutputs` saídas e começa.
    // Só um driver ASIO aberto por vez no processo. Chamar na thread da interface (COM STA).
    bool open(const std::string& clsid, double sampleRate, int wantBuffer, int maxOutputs, RenderFn fn, void* user,
              void* windowHandle, std::string& err);
    void close();
    bool isOpen() const { return open_; }

    std::string driverName() const { return name_; }
    int outputs() const { return outputs_; }            // saídas abertas (≤ maxOutputs)
    int driverOutputs() const { return driverOutputs_; }  // saídas que o driver tem
    int bufferFrames() const { return buffer_; }
    double sampleRate() const { return rate_; }
    int outputLatency() const { return latency_; }  // quadros, como o driver informa
    long sampleType() const { return type_; }

    // O driver pediu para ser reaberto (mudou o buffer ou a taxa no painel dele). Lê e limpa.
    bool takeResetRequest() { return reset_.exchange(false); }
    // Painel de controle do driver (janela do fabricante).
    void controlPanel();

private:
    void process(long index);
    static void cbBufferSwitch(long index, long direct);
    static void cbRateChanged(double rate);
    static long cbMessage(long selector, long value, void* message, double* opt);
    static void* cbBufferSwitchTimeInfo(void* params, long index, long direct);

    void* drv_ = nullptr;  // IASIO*
    bool open_ = false;
    bool comInit_ = false;
    bool started_ = false;
    bool buffersCreated_ = false;
    bool outputReady_ = false;
    std::string name_;
    int outputs_ = 0;
    int driverOutputs_ = 0;
    int buffer_ = 0;
    double rate_ = 0;
    int latency_ = 0;
    long type_ = 0;
    RenderFn fn_ = nullptr;
    void* user_ = nullptr;
    std::vector<void*> bufs_;      // [canal * 2 + metade]
    std::vector<long> types_;      // tipo de cada canal
    std::vector<float> scratch_;   // intercalado, buffer_ * outputs_
    std::atomic<bool> reset_{false};
};

}  // namespace palco::asio
