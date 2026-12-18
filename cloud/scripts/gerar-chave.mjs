// Gera o par de chaves da licença do Palco (Ed25519). Rode UMA vez e guarde a chave privada.
//   node scripts/gerar-chave.mjs
// - A chave PÚBLICA (hex) vai no build do app: cmake -DPALCO_LICENCA_CHAVE=<hex>
// - A chave PRIVADA (JWK) vai só para a nuvem, como segredo: npx wrangler secret put LICENSE_PRIVATE_JWK
// Quem tiver a privada consegue emitir licenças: não coloque no Git nem em conversa.
import { generateKeyPairSync } from "node:crypto";
const { publicKey, privateKey } = generateKeyPairSync("ed25519");
const pub = Buffer.from(publicKey.export({ format: "jwk" }).x, "base64url").toString("hex");
console.log("CHAVE PÚBLICA (hex, vai no app):\n" + pub + "\n");
console.log("CHAVE PRIVADA (JWK, só para o segredo LICENSE_PRIVATE_JWK):\n" + JSON.stringify(privateKey.export({ format: "jwk" })));
