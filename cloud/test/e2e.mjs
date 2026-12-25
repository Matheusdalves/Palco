// Teste de ponta a ponta da Nuvem do Palco: o mesmo código da Netlify Function, com Postgres em memória (PGlite).
// Uso: npm test      (opcional: PALCO_LICENCA_PUB=<hex> confere a assinatura com a chave pública)
import { createHash, generateKeyPairSync } from "node:crypto";
import { PGlite } from "@electric-sql/pglite";
import { ensureSchema, makeDb } from "../src/db.ts";
import * as mod from "../src/index.ts";
const handler = mod.default?.fetch ? mod.default : mod.default.default;

const BASE = "http://palco.test";
// E2E_DATABASE_URL=postgres://... testa num Postgres de verdade (driver pg, como no Supabase); sem ela, PGlite em memória.
let query;
if (process.env.E2E_DATABASE_URL) {
  const { default: pgDriver } = await import("pg");
  const pool = new pgDriver.Pool({ connectionString: process.env.E2E_DATABASE_URL });
  query = async (text, params) => (await pool.query(text, params)).rows;
} else {
  const pg = new PGlite();
  query = async (text, params) => (await pg.query(text, params)).rows;
}
await ensureSchema(query);

// armazenamento de arquivos em memória (só nos testes; em produção os links vão para um S3)
const mem = new Map();
const VS = {
  async put(k, body) { mem.set(k, Buffer.from(await new Response(body).arrayBuffer())); },
  async get(k) { const b = mem.get(k); return b ? { body: new Response(b).body, size: b.length } : null; },
  async head(k) { const b = mem.get(k); return b ? { size: b.length } : null; },
  async list({ prefix }) { return { objects: [...mem.keys()].filter((k) => k.startsWith(prefix)).map((key) => ({ key })) }; },
  async delete(keys) { for (const k of [].concat(keys)) mem.delete(k); },
};
const { publicKey: lp, privateKey: lk } = generateKeyPairSync("ed25519");
if (!process.env.PALCO_LICENCA_PUB) process.env.PALCO_LICENCA_PUB = Buffer.from(lp.export({ format: "jwk" }).x, "base64url").toString("hex");
const env = {
  DB: makeDb(query), VS, ENVIRONMENT: "dev", APP_SECRET: "teste", ASAAS_WEBHOOK_TOKEN: "webhook-teste",
  LICENSE_PRIVATE_JWK: JSON.stringify(lk.export({ format: "jwk" })),
};
// fetch do teste: tudo que é do servidor vai direto para o handler
const realFetch = globalThis.fetch;
globalThis.fetch = (url, init) => {
  const u = String(url);
  return u.startsWith(BASE) ? handler.fetch(new Request(u, init), env) : realFetch(url, init);
};

let ok = 0;
const check = (cond, msg) => {
  if (!cond) {
    console.error("FALHOU:", msg);
    process.exit(1);
  }
  ok++;
  console.log("ok -", msg);
};
async function call(method, path, { token, body } = {}) {
  const r = await fetch(BASE + path, {
    method,
    headers: { "content-type": "application/json", ...(token ? { authorization: `Bearer ${token}` } : {}) },
    body: body ? JSON.stringify(body) : undefined,
  });
  return { status: r.status, data: await r.json().catch(() => ({})) };
}
async function login(email, deviceId, platform) {
  const c = await call("POST", "/v1/auth/code", { body: { email } });
  const v = await call("POST", "/v1/auth/verify", { body: { email, code: c.data.dev_code, device_id: deviceId, device_name: deviceId, platform } });
  return v;
}
const sha = (b) => createHash("sha256").update(b).digest("hex");
const email = `teste+${Date.now()}@exemplo.com`;

const plans = await call("GET", "/v1/plans");
check(plans.data.plans.length === 7, "sete planos");

const bad = await call("POST", "/v1/auth/verify", { body: { email, code: "000000", device_id: "pc-00000001", platform: "windows" } });
check(bad.status === 400, "código sem pedido é recusado");

const pc = await login(email, "pc-00000001", "windows");
check(pc.status === 200 && pc.data.token, "login no computador");
const T = pc.data.token;
check(pc.data.account.active === false, "conta nova sem plano");

const files = [
  { path: "Musica.palco", data: Buffer.from("title Teste\nbpm 120\n") },
  { path: "Stems/Bateria.wav", data: Buffer.alloc(4096, 7) },
];
const meta = files.map((f) => ({ path: f.path, size: f.data.length, sha256: sha(f.data) }));
const noPlan = await call("POST", "/v1/songs", { token: T, body: { title: "Teste", files: meta } });
check(noPlan.status === 402, "sem plano não envia");

// simula a assinatura criada pelo checkout (Asaas não configurado no teste) e o aviso de pagamento
const uid = (await call("GET", "/v1/me", { token: T })).data;
const userId = (await query("SELECT id FROM palco_users WHERE email = $1", [email]))[0].id;
await query(
  "INSERT INTO palco_subscriptions (user_id, plan, period, extra_devices, status, paid_until, asaas_subscription_id, updated_at) VALUES ($1, 'nuvem20', 'mensal', 0, 'pendente', 0, $2, 0)",
  [userId, `sub_${userId}`],
);
const wrongHook = await fetch(BASE + "/v1/webhooks/asaas", { method: "POST", body: "{}", headers: { "asaas-access-token": "x" } });
check(wrongHook.status === 401, "webhook com token errado é recusado");
const hook = await fetch(BASE + "/v1/webhooks/asaas", {
  method: "POST",
  headers: { "asaas-access-token": "webhook-teste", "content-type": "application/json" },
  body: JSON.stringify({ event: "PAYMENT_CONFIRMED", payment: { subscription: `sub_${userId}`, dueDate: new Date().toISOString().slice(0, 10) } }),
});
check(hook.status === 200, "webhook de pagamento aceito");
const me = await call("GET", "/v1/me", { token: T });
check(me.data.active && me.data.song_limit === 20 && me.data.device_limit === 3, "plano ativo: 20 músicas, 3 aparelhos");

const evil = await call("POST", "/v1/songs", { token: T, body: { title: "x", files: [{ path: "../x", size: 1, sha256: sha("x") }] } });
check(evil.status === 400, "caminho com .. é recusado");
const big = await call("POST", "/v1/songs", { token: T, body: { title: "x", files: [{ path: "a.wav", size: 2 * 1024 ** 3, sha256: sha("x") }] } });
check(big.status === 413, "música acima de 1,5 GB é recusada");

const created = await call("POST", "/v1/songs", { token: T, body: { title: "Teste", artist: "Banda", key: "G", bpm: 120, files: meta } });
check(created.status === 200 && created.data.uploads.length === 2, "envio começado");
const early = await call("POST", `/v1/songs/${created.data.id}/complete`, { token: T });
check(early.status === 409 && early.data.missing.length === 2, "concluir sem arquivos aponta o que falta");
for (const u of created.data.uploads) {
  const f = files.find((x) => x.path === u.path);
  const r = await fetch(u.url, { method: "PUT", body: f.data });
  check(r.ok, `arquivo enviado: ${u.path}`);
}
const done = await call("POST", `/v1/songs/${created.data.id}/complete`, { token: T });
check(done.status === 200, "envio concluído");
const list = await call("GET", "/v1/songs", { token: T });
check(list.data.songs.length === 1 && list.data.songs[0].status === "pronta" && list.data.songs[0].files.length === 2, "lista com a música pronta");

const tab1 = await login(email, "tablet-00000001", "android");
const dl = await call("GET", `/v1/songs/${created.data.id}/download`, { token: tab1.data.token });
check(dl.status === 200 && dl.data.files.length === 2, "tablet liberado baixa a música");
for (const f of dl.data.files) {
  const r = await fetch(f.url);
  const b = Buffer.from(await r.arrayBuffer());
  check(sha(b) === f.sha256, `download confere: ${f.path}`);
}
const tab2 = await login(email, "celular-00000002", "ios");
check(tab2.status === 200 && tab2.data.account.this_device_allowed, "3º aparelho (plano inclui 3) entra");
const web = await login(email, "web-00000000-site", "web");
check(web.status === 200, "o site não ocupa vaga");
const tab3 = await login(email, "tablet-00000003", "android");
check(tab3.status === 403 && tab3.data.error === "limite_aparelhos" && /\/dispositivos$/.test(tab3.data.url), "4º aparelho: capacidade máxima excedida, com o link da página");
const page = await fetch(BASE + "/dispositivos");
check(page.ok && (await page.text()).includes("Meus dispositivos"), "página Meus dispositivos no ar");
await call("DELETE", "/v1/devices/tablet-00000001", { token: web.data.token });
const tab3b = await login(email, "tablet-00000003", "android");
check(tab3b.status === 200, "removendo um no site, o novo aparelho entra");
const dl3 = await call("GET", `/v1/songs/${created.data.id}/download`, { token: tab3b.data.token });
check(dl3.status === 200, "e baixa as músicas");
check((await call("GET", "/v1/me", { token: tab1.data.token })).status === 401, "o aparelho removido perde a sessão");

const tampered = new URL(dl.data.files[0].url);
tampered.searchParams.set("e", String(Number(tampered.searchParams.get("e")) + 1));
check((await fetch(tampered)).status === 403, "link adulterado é recusado");

// licença do computador (tipo Waves): assinada, presa ao aparelho, vence em 30 dias
{
  const L = await call("POST", "/v1/license", { token: T });
  check(L.status === 200 && /^[\w-]+\.[\w-]+$/.test(L.data.license ?? ""), "licença do computador emitida");
  const payload = Buffer.from(L.data.license.split(".")[0], "base64url").toString();
  check(payload.includes("aparelho=pc-00000001") && payload.includes(`email=${email}`), "licença presa ao aparelho e à conta");
  check(L.data.pro === false && payload.includes("pro=0"), "plano só de nuvem não libera o Palco Pro");
  const exp = Number(payload.match(/vence=(\d+)/)[1]), iss = Number(payload.match(/emitida=(\d+)/)[1]);
  check(exp - iss === 30 * 86400, "licença vale 30 dias");
  if (process.env.PALCO_LICENCA_PUB) {
    const { createPublicKey, verify } = await import("node:crypto");
    const pub = createPublicKey({ key: { kty: "OKP", crv: "Ed25519", x: Buffer.from(process.env.PALCO_LICENCA_PUB, "hex").toString("base64url") }, format: "jwk" });
    const sig = Buffer.from(L.data.license.split(".")[1], "base64url");
    check(verify(null, Buffer.from(payload), pub, sig), "assinatura confere com a chave pública");
  }
  check((await call("POST", "/v1/license", {})).status === 401, "licença exige login");
  env.CORTESIA_EMAILS = `outro@x.com, ${email.toUpperCase()}`;
  const C = await call("POST", "/v1/license", { token: T });
  const cp = Buffer.from(C.data.license.split(".")[0], "base64url").toString();
  check(C.data.pro === true && cp.includes("pro=1") && cp.includes("plano=cortesia"), "testador (CORTESIA_EMAILS) recebe o Palco Pro");
  delete env.CORTESIA_EMAILS;
}

{
  env.ADMIN_KEY = "chave-de-teste";
  const hk = await fetch(BASE + "/v1/webhooks/kiwify?x=1", { method: "POST", headers: { "content-type": "application/json", "x-kiwify-algo": "z" }, body: JSON.stringify({ webhook_event_type: "compra_aprovada" }) });
  check(hk.status === 200, "aviso da Kiwify é registrado");
  const logBad = await call("GET", "/v1/admin/webhook-log?chave=errada");
  check(logBad.status === 403, "registro de avisos exige a chave");
  const logOk = await call("GET", "/v1/admin/webhook-log?chave=chave-de-teste");
  check(logOk.status === 200 && logOk.data.count === 1 && logOk.data.events[0].body.includes("compra_aprovada") && logOk.data.events[0].headers.includes("x-kiwify-algo"), "registro mostra o aviso cru");
}
// login por senha, administrador e liberação de acesso
{
  env.ADMIN_EMAILS = "admin@palco.test";
  env.ADMIN_KEY = "senha-do-admin-1";
  env.DOWNLOAD_URL_WINDOWS = "https://exemplo.test/Palco-Setup.exe";
  const user = `pessoa+${Date.now()}@exemplo.com`;
  const short = await call("POST", "/v1/auth/register", { body: { email: user, password: "curta" } });
  check(short.status === 400, "senha curta é recusada");
  const reg = await call("POST", "/v1/auth/register", { body: { email: user, password: "minha-senha-1" } });
  check(reg.status === 200 && reg.data.token && reg.data.account.access === false && reg.data.account.admin === false, "conta criada, sem acesso liberado");
  const dup = await call("POST", "/v1/auth/register", { body: { email: user, password: "outra-senha-1" } });
  check(dup.status === 409, "e-mail repetido é recusado");
  const lock0 = await call("GET", "/v1/download/windows", { token: reg.data.token });
  check(lock0.status === 403 && lock0.data.error === "sem_acesso", "sem liberação não baixa");
  const lic0 = await call("POST", "/v1/license", { token: reg.data.token });
  check(lic0.status === 200 && lic0.data.pro === false, "sem liberação o app fica sem Palco Pro");
  const adminReg = await call("POST", "/v1/auth/register", { body: { email: "admin@palco.test", password: "tentando-1234" } });
  check(adminReg.status === 403, "ninguém cria conta com o e-mail do administrador");
  const adminBad = await call("POST", "/v1/auth/login", { body: { email: "admin@palco.test", password: "errada-errada" } });
  check(adminBad.status === 401, "admin com senha errada é recusado");
  const adm = await call("POST", "/v1/auth/login", { body: { email: "admin@palco.test", password: "senha-do-admin-1" } });
  check(adm.status === 200 && adm.data.account.admin === true && adm.data.account.access === true, "administrador entra com a senha de administrador");
  check((await call("GET", "/v1/admin/users", { token: reg.data.token })).status === 403, "usuário comum não vê o painel");
  const list = await call("GET", "/v1/admin/users", { token: adm.data.token });
  check(list.status === 200 && list.data.users.some((u) => u.email === user && u.granted === false), "admin vê a pessoa sem acesso");
  check((await call("POST", "/v1/admin/access", { token: adm.data.token, body: { email: user, grant: true } })).status === 200, "admin libera o acesso");
  const dl = await call("GET", "/v1/download/windows", { token: reg.data.token });
  check(dl.status === 200 && dl.data.url.endsWith("Palco-Setup.exe"), "liberado, o link de baixar aparece");
  const lic1 = await call("POST", "/v1/license", { token: reg.data.token });
  check(lic1.data.pro === true, "liberado, o app recebe o Palco Pro");
  const again = await call("POST", "/v1/auth/login", { body: { email: user, password: "minha-senha-1" } });
  check(again.status === 200 && again.data.account.access === true, "a pessoa entra de novo com a senha");
  const pre = `antes+${Date.now()}@exemplo.com`;
  await call("POST", "/v1/admin/access", { token: adm.data.token, body: { email: pre, grant: true } });
  const preReg = await call("POST", "/v1/auth/register", { body: { email: pre, password: "senha-bem-longa" } });
  check(preReg.data.account.access === true, "liberada antes de criar a conta, já entra com acesso");
  await call("POST", "/v1/admin/access", { token: adm.data.token, body: { email: user, grant: false } });
  check((await call("GET", "/v1/download/windows", { token: reg.data.token })).status === 403, "acesso removido volta a bloquear");
  for (let i = 0; i < 5; i++) await call("POST", "/v1/auth/login", { body: { email: user, password: "errada-errada" } });
  const locked = await call("POST", "/v1/auth/login", { body: { email: user, password: "minha-senha-1" } });
  check(locked.status === 429, "5 senhas erradas travam por 15 minutos");
  delete env.ADMIN_EMAILS;
}

check((await call("DELETE", `/v1/songs/${created.data.id}`, { token: T })).status === 200, "música removida");
check((await call("DELETE", "/v1/me", { token: T })).status === 200, "conta excluída");
check((await call("GET", "/v1/me", { token: T })).status === 401, "sessão some com a conta");
console.log(`\nTODOS OS TESTES PASSARAM (${ok})`);
