#pragma once
// Ponte para a 2ª interface (dispositivo agregado): a placa principal dá o relógio e gera o
// áudio de todas as saídas; as saídas da secundária passam por este FIFO e saem no ritmo do
// relógio dela. Como os relógios nunca são idênticos, a leitura é reamostrada (cúbica) com a
// razão corrigida por um controle PI sobre o nível do FIFO (até ±0,5%): sem estalo e sem
// atraso crescente. Nada é alocado em push()/pull(): tudo é criado em init().
//
// push(): só a thread de áudio da principal.  pull(): só a thread da secundária.
#include <atomic>
#include <cstdint>
#include <vector>

namespace palco {

class DeviceLink {
public:
    // channels: canais da secundária; target: frames mantidos no FIFO (o atraso da ponte).
    void init(int channels, int targetFrames, int capacityFrames);
    int channels() const { return ch_; }
    int target() const { return target_.load(std::memory_order_relaxed); }
    void setTarget(int frames);  // ajuste fino: o PI leva o nível até o novo alvo devagar
    void push(const float* interleaved, int frames, int stride, int offset);  // canais [offset, offset+channels) de cada frame
    void pull(float* out, int frames);                                       // sempre preenche (silêncio se faltar)
    int fill() const;
    double fillAverage() const { return fillPub_.load(std::memory_order_relaxed); }
    double ratio() const { return ratio_.load(std::memory_order_relaxed); }
    int underruns() const { return underruns_.load(std::memory_order_relaxed); }
    int overruns() const { return overruns_.load(std::memory_order_relaxed); }
    void reset();  // na próxima leitura, espera encher até o alvo de novo

private:
    int ch_ = 0, cap_ = 0;
    std::atomic<int> target_{0};
    std::vector<float> buf_;
    std::atomic<int64_t> w_{0};  // frames escritos (total)
    std::atomic<int64_t> r_{0};  // frames consumidos (total, parte inteira)
    double frac_ = 0;            // posição fracionária de leitura (só a thread de leitura)
    double fillAvg_ = 0;         // nível médio (só a thread de leitura)
    double integ_ = 0;           // parte integral do PI (só a thread de leitura)
    bool primed_ = false;        // já encheu até o alvo
    std::atomic<double> ratio_{1.0};
    std::atomic<double> fillPub_{0.0};
    std::atomic<int> underruns_{0}, overruns_{0};
    std::atomic<bool> resetReq_{false};
};

}  // namespace palco
