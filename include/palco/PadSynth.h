#pragma once
// Pad contínuo sintetizado: acorde aberto no tom da música (tônica, quinta,
// oitava, com sub e "shimmer" opcionais), osciladores desafinados abertos no
// estéreo, filtro passa-baixa com movimento lento e um reverb leve.
// Tudo roda na thread de áudio, sem alocar memória depois de construído.
#include <cstdint>
#include <vector>

namespace palco {

enum PadParam {
    PadBrightness,  // brilho: abertura do filtro (0..1)
    PadTimbre,      // timbre: 0 = suave (seno), 1 = rico (dente de serra)
    PadMotion,      // movimento: o filtro "respira" devagar (0..1)
    PadWidth,       // largura: desafinação e abertura estéreo (0..1)
    PadAmbience,    // ambiente: quantidade de reverb (0..1)
    PadShimmer,     // shimmer: oitava acima (0..1)
    PadSub,         // grave: oitava abaixo (0..1)
    PadAttack,      // entrada e saída, em segundos (0.2..12)
    PadOctave,      // registro: -1, 0 ou +1 oitava
    kPadParamCount
};

struct PadParams {
    float v[kPadParamCount] = {0.45f, 0.45f, 0.35f, 0.6f, 0.5f, 0.2f, 0.35f, 2.5f, 0.0f};
    float operator[](int i) const { return v[i]; }
    static float clampValue(int param, float value);
};

class PadSynth {
public:
    explicit PadSynth(double sampleRate);
    void setKey(int key);  // 0=C..11=B; troca com fade cruzado
    void setEnabled(bool enabled);
    void setParams(const PadParams& p) { params_ = p; }
    // Soma o pad em L/R (não zera antes).
    void render(float* L, float* R, int n);
    bool silent() const;

private:
    static constexpr int kNotes = 5;   // sub, tônica, quinta, oitava, shimmer
    static constexpr int kOsc = 3;     // osciladores por nota (desafinados)
    struct Voice {
        int key = -1;
        float gain = 0.0f, target = 0.0f;
        double phase[kNotes][kOsc] = {};
    };
    struct Comb {
        std::vector<float> buf;
        int pos = 0;
        float store = 0.0f;
        float process(float in, float feedback, float damp);
    };
    struct Allpass {
        std::vector<float> buf;
        int pos = 0;
        float process(float in);
    };

    void reset();
    double sr_;
    int64_t tail_ = 0;
    PadParams params_;
    bool enabled_ = false;
    Voice voices_[2];
    int current_ = 0;
    // Filtro (state variable, 2 polos) por canal e LFO.
    float lpL_[2] = {}, lpR_[2] = {};
    double lfo_ = 0.0;
    float cutoffSmooth_ = 2000.0f;
    // Reverb (estilo Freeverb, reduzido).
    Comb combL_[4], combR_[4];
    Allpass apL_[2], apR_[2];
    std::vector<float> sine_;  // tabela de seno
};

}  // namespace palco
