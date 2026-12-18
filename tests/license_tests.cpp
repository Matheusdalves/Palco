// Testes da licença do Palco (assinatura Ed25519, aparelho, validade, relógio, JSON da nuvem).
#include <cstdio>
#include <cstring>
#include <string>

#include "palco/License.h"

extern "C" {
#include "monocypher-ed25519.h"
}

using namespace palco::license;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("  FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static std::string payload(const std::string& dev, long long issued, long long expires, bool pro, const char* v = "1") {
    return std::string("v=") + v + "\nemail=fulano@exemplo.com\nplano=pro\npro=" + (pro ? "1" : "0") + "\naparelho=" + dev +
           "\nemitida=" + std::to_string(issued) + "\nvence=" + std::to_string(expires) + "\n";
}

static void test_sign_verify() {
    std::printf("assinatura e validade\n");
    uint8_t seed[32], sk[64], pk[32];
    for (int i = 0; i < 32; ++i) seed[i] = uint8_t(i * 7 + 1);
    crypto_ed25519_key_pair(sk, pk, seed);
    const std::string dev = machineHash("maquina-de-teste");
    CHECK(dev.size() == 32);
    CHECK(dev == machineHash("maquina-de-teste"));
    CHECK(dev != machineHash("outra-maquina"));
    const long long t0 = 1800000000;
    const std::string tok = signForTests(payload(dev, t0, t0 + 30 * 86400, true), sk);

    Info a = verify(tok, pk, dev, t0 + 10);
    CHECK(a.ok && a.pro);
    CHECK(a.email == "fulano@exemplo.com" && a.plan == "pro" && a.expires == t0 + 30 * 86400);

    CHECK(!verify(tok, pk, machineHash("outra-maquina"), t0 + 10).ok);       // outro computador
    CHECK(!verify(tok, pk, dev, t0 + 31 * 86400).ok);                        // venceu
    CHECK(!verify(tok, pk, dev, t0 + 10, t0 + 5 * 86400).ok);                 // relógio voltado
    CHECK(verify(tok, pk, dev, t0 + 10, t0 + 86400).ok);                      // pequena diferença tolera
    CHECK(!verify("", pk, dev, t0).ok);
    CHECK(!verify("lixo", pk, dev, t0).ok);

    // editar o texto (ex.: trocar pro=0 por pro=1 ou a data) quebra a assinatura
    const std::string semPro = signForTests(payload(dev, t0, t0 + 30 * 86400, false), sk);
    Info b = verify(semPro, pk, dev, t0 + 10);
    CHECK(b.ok && !b.pro);
    std::string body;
    CHECK(b64urlDecode(semPro.substr(0, semPro.find('.')), body));
    const size_t at = body.find("pro=0");
    CHECK(at != std::string::npos);
    body.replace(at, 5, "pro=1");
    const std::string forged = b64urlEncode(body) + semPro.substr(semPro.find('.'));
    CHECK(!verify(forged, pk, dev, t0 + 10).ok);

    // outra chave (alguém tentando gerar a própria licença) não passa
    uint8_t seed2[32], sk2[64], pk2[32];
    for (int i = 0; i < 32; ++i) seed2[i] = uint8_t(200 - i);
    crypto_ed25519_key_pair(sk2, pk2, seed2);
    CHECK(!verify(signForTests(payload(dev, t0, t0 + 86400, true), sk2), pk, dev, t0 + 10).ok);

    // versão de formato desconhecida
    CHECK(!verify(signForTests(payload(dev, t0, t0 + 86400, true, "2"), sk), pk, dev, t0 + 10).ok);
}

// Assinatura feita pelo Node (crypto.sign(null, msg, chave Ed25519)), a mesma API que a nuvem usa
// (WebCrypto Ed25519): garante que o servidor e o app falam o mesmo formato.
static void test_node_vector() {
    std::printf("assinatura vinda do servidor\n");
    uint8_t pk[32];
    CHECK(parseKeyHex("f3faa770c2ae740c87d1c6a88cc6b6f007976759da9635fe439934ccac058b00", pk));
    const std::string dev = "0123456789abcdef0123456789abcdef";
    Info a = verify("dj0xCmVtYWlsPXRlc3RlQGV4ZW1wbG8uY29tCnBsYW5vPXBybwpwcm89MQphcGFyZWxobz0wMTIzNDU2Nzg5YWJjZGVmMDEyMzQ1Njc4OWFiY2RlZgplbWl0aWRhPTE4MDAwMDAwMDAKdmVuY2U9MTgwMjU5MjAwMAo.MzhmKh-K5MZIadYihu8xwbvtxPGf4x8pRY77vTj5dx7CNUpCTm4a_Ktth61eONn-FFU9Yw8uBe4jfDncL-y9Dw", pk, dev, 1800000100);
    CHECK(a.ok && a.pro && a.email == "teste@exemplo.com");
}

static void test_b64_json() {
    std::printf("base64url e JSON\n");
    for (const std::string s : {std::string(""), std::string("a"), std::string("ab"), std::string("abc"), std::string("\xff\x00\x10", 3)}) {
        std::string back;
        CHECK(b64urlDecode(b64urlEncode(s), back) && back == s);
    }
    CHECK(b64urlEncode("\xfb\xff") == "-_8");
    const std::string j = R"({"token":"ab\"c","account":{"pro":true,"email":"x@y.com"},"message":"Código errado. \u00c9"})";
    CHECK(jsonString(j, "token") == "ab\"c");
    CHECK(jsonString(j, "email") == "x@y.com");
    CHECK(jsonBool(j, "pro"));
    CHECK(!jsonBool(j, "nada"));
    CHECK(jsonString(j, "message") == "Código errado. \xc3\x89");
    CHECK(jsonEscape("a\"b\\c\n") == "a\\\"b\\\\c\\u000a");
    uint8_t k[32];
    CHECK(!parseKeyHex("12", k));
    CHECK(!parseKeyHex(std::string(64, 'z'), k));
}

int main() {
    test_sign_verify();
    test_node_vector();
    test_b64_json();
    std::printf("\n%s (%d falha(s))\n", g_failures ? "FALHOU" : "TODOS OS TESTES PASSARAM", g_failures);
    return g_failures ? 1 : 0;
}
