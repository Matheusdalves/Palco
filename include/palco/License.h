#pragma once
// Licença do Palco (modelo "tipo Waves"): a conta entra pelo código no e-mail, a nuvem devolve
// uma licença ASSINADA (Ed25519) presa a este computador, e o app confere a assinatura sem
// internet. Ninguém consegue inventar ou editar uma licença sem a chave privada, que só a
// nuvem tem. A licença vale alguns dias offline (30 por padrão) e o app renova quando tem rede.
//
// Formato: base64url(texto) "." base64url(assinatura de 64 bytes). O texto tem uma linha por
// campo, "chave=valor":
//   v=1
//   email=fulano@exemplo.com
//   plano=pro            (id do plano; "cortesia" para testadores)
//   pro=1                (1 = Palco liberado no computador)
//   aparelho=<id>        (machineHash deste computador)
//   emitida=<unix>
//   vence=<unix>
#include <cstdint>
#include <string>

namespace palco::license {

struct Info {
    bool ok = false;          // assinatura certa, deste aparelho e dentro da validade
    std::string why;          // motivo quando !ok (em português, para mostrar)
    std::string email, plan;
    bool pro = false;         // ok && pro: Palco liberado
    std::string device;
    int64_t issued = 0, expires = 0;
};

// Confere a licença. publicKey: chave pública Ed25519 (32 bytes).
// lastSeen: maior horário já visto neste computador (relógio voltado mais de 2 dias = recusa).
Info verify(const std::string& token, const uint8_t publicKey[32], const std::string& deviceId, int64_t now, int64_t lastSeen = 0);

// "a1b2..." (64 dígitos hexadecimais) -> 32 bytes. false se inválida.
bool parseKeyHex(const std::string& hex, uint8_t out[32]);

// Identificação deste computador para a nuvem: hash (BLAKE2b, 16 bytes em hex) do id da máquina.
// O id cru (MachineGuid no Windows, IOPlatformUUID no Mac) nunca sai do computador.
std::string machineHash(const std::string& rawMachineId);

std::string b64urlEncode(const std::string& bytes);
bool b64urlDecode(const std::string& text, std::string& out);

// JSON mínimo das respostas da nuvem (o servidor é nosso): valor de "chave":"texto" ou "chave":true/false.
std::string jsonString(const std::string& json, const std::string& key);
bool jsonBool(const std::string& json, const std::string& key);
// Escapa um texto para dentro de aspas no JSON.
std::string jsonEscape(const std::string& s);

// Só para testes e ferramentas: assina um texto com a chave privada (64 bytes do Monocypher).
std::string signForTests(const std::string& payload, const uint8_t secretKey[64]);

}  // namespace palco::license
