// Aviso de atualização: comparação de versões e leitura da Release do GitHub (sem rede).
#include <cstdio>
#include <cstdlib>
#include <string>

#include "Updater.h"

#define CHECK(c) do { if (!(c)) { std::printf("FALHOU: %s (linha %d)\n", #c, __LINE__); std::exit(1); } } while (0)

int main() {
    using namespace updater;
    CHECK(compare("38.2.0", "38.2.0") == 0);
    CHECK(compare("38.2.0", "38.10.0") < 0);   // número a número, não texto
    CHECK(compare("39.0.0", "38.99.9") > 0);
    CHECK(compare("v38.2", "38.2.0") == 0);
    CHECK(compare("38.2.0", "38.2.1") < 0);

    const std::string json = R"({"url":"x","html_url":"https://github.com/Matheusdalves/Palco/releases/tag/v99.0.0",
      "tag_name":"v99.0.0","name":"Palco 99.0.0","body":"Novidades:\n- aviso de atualiza\u00e7\u00e3o",
      "assets":[{"name":"Palco-99.0.0.dmg","size":1234,"browser_download_url":"https://example.com/Palco-99.0.0.dmg"},
                {"name":"Palco-Setup-99.0.0.exe","size":5678,"browser_download_url":"https://example.com/Palco-Setup-99.0.0.exe"}]})";
    const Info i = parseRelease(json);
    CHECK(i.ok && i.version == "99.0.0" && i.newer);
    CHECK(i.notes.find("atualização") != std::string::npos);
    CHECK(i.pageUrl.find("v99.0.0") != std::string::npos);
#ifdef _WIN32
    CHECK(i.assetName == "Palco-Setup-99.0.0.exe" && i.assetSize == 5678);
#else
    CHECK(i.assetName == "Palco-99.0.0.dmg" && i.assetSize == 1234);
#endif
    CHECK(i.assetUrl.rfind("https://example.com/", 0) == 0);

    CHECK(!parseRelease("{}").ok);
    const Info same = parseRelease("{\"tag_name\":\"v" + currentVersion() + "\",\"assets\":[]}");
    CHECK(same.ok && !same.newer && same.assetUrl.empty());
    std::printf("TODOS OS TESTES PASSARAM\n");
    return 0;
}
