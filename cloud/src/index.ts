// Nuvem do Palco: servidor (Cloudflare Workers + D1 + R2).
// Login por código no e-mail, planos de 20/50/100 músicas, aparelhos do Palco Live,
// envio dos VS pelo computador e download no celular/tablet, cobrança pelo Asaas (Pix/cartão).
// Os VS ficam no R2: <usuário>/<música>/<caminho do arquivo>.
import { AwsClient } from "aws4fetch";
import { DEVICES_PAGE } from "./site";
import type { Db, ObjectStore } from "./db";
import { EXTRA_DEVICE, findPlan, GRACE_DAYS, INCLUDED_DEVICES, MAX_DEVICES, MAX_FILES_PER_SONG, MAX_SONG_BYTES, PLANS, priceCents } from "./plans";

export interface Env {
  DB: Db;
  VS: ObjectStore;
  ENVIRONMENT?: string;            // "dev" devolve o código de login na resposta (sem e-mail); em produção NUNCA "dev"
  APP_SECRET: string;              // assina os links de envio/download no modo sem credenciais do R2
  PUBLIC_URL?: string;             // ex.: https://nuvem.palco.app
  DEVICES_URL?: string;            // página "Meus dispositivos" do site (ex.: https://palco.app/conta.html#dispositivos)
  // R2 pela API S3 (links diretos, sem passar pelo servidor)
  R2_ACCOUNT_ID?: string;
  R2_BUCKET?: string;
  R2_ACCESS_KEY_ID?: string;
  R2_SECRET_ACCESS_KEY?: string;
  // e-mail do código (Resend)
  RESEND_API_KEY?: string;
  EMAIL_FROM?: string;
  // cobrança (Asaas)
  ASAAS_API_KEY?: string;
  ASAAS_BASE_URL?: string;         // https://api-sandbox.asaas.com/v3 (testes) ou https://api.asaas.com/v3
  ASAAS_WEBHOOK_TOKEN?: string;
  // licença do computador (modelo "tipo Waves"): chave privada Ed25519 em JWK (segredo), validade em dias
  LICENSE_PRIVATE_JWK?: string;
  LICENSE_DAYS?: string;           // padrão 30
  // testadores: e-mails (separados por vírgula) que recebem o Palco Pro sem pagar. Só para a fase de testes.
  CORTESIA_EMAILS?: string;
  ADMIN_EMAILS?: string;           // e-mails dos administradores (separados por vírgula); a senha deles é ADMIN_KEY
  DOWNLOAD_URL_WINDOWS?: string;   // endereço do instalador (só entregue a quem foi liberado)
  DOWNLOAD_URL_MAC?: string;
  ADMIN_KEY?: string;              // chave para ler o registro de avisos da Kiwify (GET /v1/admin/webhook-log?chave=...)
}

const DAY = 86400;
const CODE_TTL = 10 * 60;
const LINK_TTL = 6 * 3600;
// O site ("web") não ocupa vaga; computador, celular e tablet ocupam.
const UNCOUNTED_PLATFORMS = new Set(["web"]);

// ---------------------------------------------------------------- utilidades

class HttpError extends Error {
  constructor(public status: number, public code: string, message: string, public extra: Record<string, unknown> = {}) {
    super(message);
  }
}

const siteUrl = (env: Env, req: Request) => env.PUBLIC_URL ?? new URL(req.url).origin;
// Para onde o aviso de "capacidade máxima de dispositivos" manda o cliente.
const devicesUrl = (env: Env, req: Request) => env.DEVICES_URL ?? `${siteUrl(env, req)}/dispositivos`;

const now = () => Math.floor(Date.now() / 1000);

function json(data: unknown, status = 200): Response {
  return new Response(JSON.stringify(data), {
    status,
    headers: { "content-type": "application/json; charset=utf-8", "access-control-allow-origin": "*" },
  });
}

function hex(buf: ArrayBuffer): string {
  return [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

async function sha256(s: string): Promise<string> {
  return hex(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(s)));
}

function randomHex(bytes: number): string {
  const a = new Uint8Array(bytes);
  crypto.getRandomValues(a);
  return hex(a.buffer);
}

function randomCode(): string {
  const a = new Uint32Array(1);
  crypto.getRandomValues(a);
  return String(a[0] % 1000000).padStart(6, "0");
}

async function hmac(secret: string, data: string): Promise<string> {
  const key = await crypto.subtle.importKey("raw", new TextEncoder().encode(secret), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
  return hex(await crypto.subtle.sign("HMAC", key, new TextEncoder().encode(data)));
}

async function body<T>(req: Request): Promise<T> {
  try {
    return (await req.json()) as T;
  } catch {
    throw new HttpError(400, "json_invalido", "Corpo da requisição inválido.");
  }
}

function normEmail(e: unknown): string {
  const s = String(e ?? "").trim().toLowerCase();
  if (!/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(s) || s.length > 200) throw new HttpError(400, "email_invalido", "E-mail inválido.");
  return s;
}

// Caminho relativo seguro dentro da pasta do VS (sem .., sem barra inicial).
function safePath(p: unknown): string {
  const s = String(p ?? "").replace(/\\/g, "/");
  if (!s || s.length > 300 || s.startsWith("/") || s.split("/").some((part) => part === "" || part === "." || part === ".."))
    throw new HttpError(400, "caminho_invalido", `Caminho de arquivo inválido: ${s}`);
  return s;
}

function objectKey(userId: string, songId: string, path: string) {
  return `${userId}/${songId}/${path}`;
}

// ---------------------------------------------------------------- conta e sessão

interface Session {
  userId: string;
  deviceId: string;
  email: string;
}

async function auth(req: Request, env: Env): Promise<Session> {
  const h = req.headers.get("authorization") ?? "";
  const token = h.startsWith("Bearer ") ? h.slice(7).trim() : "";
  if (!token) throw new HttpError(401, "sem_login", "Entre na sua conta.");
  const row = await env.DB.prepare(
    "SELECT s.user_id, s.device_id, u.email FROM palco_sessions s JOIN palco_users u ON u.id = s.user_id WHERE s.token_hash = ?",
  )
    .bind(await sha256(token))
    .first<{ user_id: string; device_id: string; email: string }>();
  if (!row) throw new HttpError(401, "sessao_expirada", "Sessão expirada. Entre de novo.");
  await env.DB.batch([
    env.DB.prepare("UPDATE palco_sessions SET last_seen = ? WHERE token_hash = ?").bind(now(), await sha256(token)),
    env.DB.prepare("UPDATE palco_devices SET last_seen = ? WHERE user_id = ? AND id = ?").bind(now(), row.user_id, row.device_id),
  ]);
  return { userId: row.user_id, deviceId: row.device_id, email: row.email };
}

interface Entitlement {
  active: boolean;
  plan: (typeof PLANS)[number] | null;
  period: string | null;
  status: string;
  paidUntil: number;
  songLimit: number;
  deviceLimit: number;
  extraDevices: number;
}

async function entitlement(env: Env, userId: string): Promise<Entitlement> {
  const sub = await env.DB.prepare("SELECT * FROM palco_subscriptions WHERE user_id = ?").bind(userId).first<{
    plan: string;
    period: string;
    extra_devices: number;
    status: string;
    paid_until: number;
  }>();
  const plan = sub ? findPlan(sub.plan) ?? null : null;
  const active = !!sub && !!plan && sub.status !== "cancelada" && sub.paid_until + GRACE_DAYS * DAY > now();
  return {
    active,
    plan,
    period: sub?.period ?? null,
    status: sub?.status ?? "sem_plano",
    paidUntil: sub?.paid_until ?? 0,
    songLimit: active && plan ? plan.songs : 0,
    // sem plano ativo a conta ainda entra (para assinar), com o limite básico
    deviceLimit: active && plan ? Math.min(MAX_DEVICES, plan.devices + (sub?.extra_devices ?? 0)) : INCLUDED_DEVICES,
    extraDevices: sub?.extra_devices ?? 0,
  };
}

async function sendCode(env: Env, email: string, code: string): Promise<void> {
  if (!env.RESEND_API_KEY) {
    if (env.ENVIRONMENT === "dev") return;  // em testes o código volta na resposta
    throw new HttpError(503, "email_nao_configurado", "Envio de e-mail não configurado.");
  }
  const r = await fetch("https://api.resend.com/emails", {
    method: "POST",
    headers: { authorization: `Bearer ${env.RESEND_API_KEY}`, "content-type": "application/json" },
    body: JSON.stringify({
      from: env.EMAIL_FROM ?? "Palco <nao-responda@palco.app>",
      to: [email],
      subject: `Seu código do Palco: ${code}`,
      text: `Use este código para entrar no Palco: ${code}\n\nEle vale por 10 minutos. Se não foi você, ignore este e-mail.`,
    }),
  });
  if (!r.ok) throw new HttpError(502, "email_falhou", "Não consegui enviar o e-mail. Tente de novo.");
}

async function authCode(req: Request, env: Env): Promise<Response> {
  const { email: raw } = await body<{ email: string }>(req);
  const email = normEmail(raw);
  const code = randomCode();
  await env.DB.prepare(
    "INSERT INTO palco_codes (email, code_hash, expires_at, attempts) VALUES (?, ?, ?, 0) ON CONFLICT(email) DO UPDATE SET code_hash = excluded.code_hash, expires_at = excluded.expires_at, attempts = 0",
  )
    .bind(email, await sha256(`${email}:${code}`), now() + CODE_TTL)
    .run();
  await sendCode(env, email, code);
  return json(env.ENVIRONMENT === "dev" ? { ok: true, dev_code: code } : { ok: true });
}

async function authVerify(req: Request, env: Env): Promise<Response> {
  const b = await body<{ email: string; code: string; device_id: string; device_name?: string; platform: string }>(req);
  const email = normEmail(b.email);
  const deviceId = String(b.device_id ?? "").trim();
  const platform = String(b.platform ?? "").trim();
  if (!/^[A-Za-z0-9-]{8,64}$/.test(deviceId)) throw new HttpError(400, "aparelho_invalido", "Identificação do aparelho inválida.");
  if (!["windows", "mac", "linux", "ios", "android", "web"].includes(platform)) throw new HttpError(400, "plataforma_invalida", "Plataforma inválida.");

  const row = await env.DB.prepare("SELECT code_hash, expires_at, attempts FROM palco_codes WHERE email = ?").bind(email).first<{
    code_hash: string;
    expires_at: number;
    attempts: number;
  }>();
  if (!row || row.expires_at < now() || row.attempts >= 5) throw new HttpError(400, "codigo_expirado", "Código expirado. Peça outro.");
  if (row.code_hash !== (await sha256(`${email}:${String(b.code ?? "").trim()}`))) {
    await env.DB.prepare("UPDATE palco_codes SET attempts = attempts + 1 WHERE email = ?").bind(email).run();
    throw new HttpError(400, "codigo_errado", "Código errado.");
  }
  await env.DB.prepare("DELETE FROM palco_codes WHERE email = ?").bind(email).run();

  const user = await getOrCreateUser(env, email);
  return openSession(env, req, user.id, deviceId, String(b.device_name ?? platform), platform);
}

async function getOrCreateUser(env: Env, email: string): Promise<{ id: string }> {
  let user = await env.DB.prepare("SELECT id FROM palco_users WHERE email = ?").bind(email).first<{ id: string }>();
  if (!user) {
    user = { id: crypto.randomUUID() };
    await env.DB.prepare("INSERT INTO palco_users (id, email, created_at) VALUES (?, ?, ?)").bind(user.id, email, now()).run();
  }
  return user;
}

// Abre a sessão: confere o limite de aparelhos, registra o aparelho e devolve o token.
async function openSession(env: Env, req: Request, userId: string, deviceId: string, deviceName: string, platform: string): Promise<Response> {
  const user = { id: userId };
  // Limite de aparelhos: um aparelho novo além do limite não entra; o cliente remove um no site.
  if (!UNCOUNTED_PLATFORMS.has(platform)) {
    const known = await env.DB.prepare("SELECT 1 FROM palco_devices WHERE user_id = ? AND id = ?").bind(user.id, deviceId).first();
    if (!known) {
      const ent = await entitlement(env, user.id);
      const used = await env.DB.prepare("SELECT COUNT(*)::int AS n FROM palco_devices WHERE user_id = ? AND platform <> 'web'").bind(user.id).first<{ n: number }>();
      if ((used?.n ?? 0) >= ent.deviceLimit) {
        const url = devicesUrl(env, req);
        throw new HttpError(
          403,
          "limite_aparelhos",
          `Capacidade máxima de dispositivos excedida (${ent.deviceLimit}). Remova um dispositivo no site: ${url}`,
          { url, device_limit: ent.deviceLimit },
        );
      }
    }
  }
  const name = deviceName.slice(0, 80);
  await env.DB.prepare(
    "INSERT INTO palco_devices (user_id, id, name, platform, created_at, last_seen) VALUES (?, ?, ?, ?, ?, ?) ON CONFLICT(user_id, id) DO UPDATE SET name = excluded.name, last_seen = excluded.last_seen",
  )
    .bind(user.id, deviceId, name, platform, now(), now())
    .run();
  const token = randomHex(32);
  await env.DB.prepare("INSERT INTO palco_sessions (token_hash, user_id, device_id, created_at, last_seen) VALUES (?, ?, ?, ?, ?)")
    .bind(await sha256(token), user.id, deviceId, now(), now())
    .run();
  return json({ token, account: await accountInfo(env, user.id, deviceId) });
}

// Aparelhos liberados: os mais antigos, até o limite do plano (se o plano diminuir, os mais novos ficam bloqueados).
async function liveDevices(env: Env, userId: string, limit: number) {
  const { results } = await env.DB.prepare("SELECT id, name, platform, created_at, last_seen FROM palco_devices WHERE user_id = ? ORDER BY created_at, id")
    .bind(userId)
    .all<{ id: string; name: string; platform: string; created_at: number; last_seen: number }>();
  let used = 0;
  return results.map((d) => {
    const live = !UNCOUNTED_PLATFORMS.has(d.platform);
    const allowed = !live || used < limit;
    if (live && allowed) used++;
    return { ...d, counts: live, allowed };
  });
}

async function accountInfo(env: Env, userId: string, deviceId: string) {
  const ent = await entitlement(env, userId);
  const user = await env.DB.prepare("SELECT email FROM palco_users WHERE id = ?").bind(userId).first<{ email: string }>();
  const devices = await liveDevices(env, userId, ent.deviceLimit);
  const songs = await env.DB.prepare("SELECT COUNT(*)::int AS n, COALESCE(SUM(total_bytes), 0) AS b FROM palco_songs WHERE user_id = ?")
    .bind(userId)
    .first<{ n: number; b: number }>();
  const me = devices.find((d) => d.id === deviceId);
  return {
    email: user?.email,
    plan: ent.plan ? { id: ent.plan.id, name: ent.plan.name, period: ent.period } : null,
    status: ent.status,
    active: ent.active,
    pro: ent.active && !!ent.plan?.pro,   // Palco Pro liberado no computador
    paid_until: ent.paidUntil,
    song_limit: ent.songLimit,
    songs_used: songs?.n ?? 0,
    bytes_used: songs?.b ?? 0,
    device_limit: ent.deviceLimit,
    devices,
    access: await hasAccess(env, user?.email ?? ""),   // liberado pelo administrador (ou testador/admin)
    admin: isAdminEmail(env, user?.email ?? ""),
    // este aparelho pode usar o Palco Live?
    this_device_allowed: !!me && me.allowed,
    devices_page: "/dispositivos",
  };
}

// Exclui a conta e tudo o que está na nuvem (exigência da Apple: apagar a conta pelo app).
async function deleteAccount(env: Env, s: Session): Promise<Response> {
  const { results } = await env.DB.prepare("SELECT id FROM palco_songs WHERE user_id = ?").bind(s.userId).all<{ id: string }>();
  for (const song of results) await deleteSongObjects(env, s.userId, song.id);
  const sub = await env.DB.prepare("SELECT asaas_subscription_id FROM palco_subscriptions WHERE user_id = ?").bind(s.userId).first<{ asaas_subscription_id: string | null }>();
  if (sub?.asaas_subscription_id && env.ASAAS_API_KEY) await asaas(env, "DELETE", `/subscriptions/${sub.asaas_subscription_id}`).catch(() => null);
  await env.DB.batch([
    env.DB.prepare("DELETE FROM palco_files WHERE song_id IN (SELECT id FROM palco_songs WHERE user_id = ?)").bind(s.userId),
    env.DB.prepare("DELETE FROM palco_songs WHERE user_id = ?").bind(s.userId),
    env.DB.prepare("DELETE FROM palco_sessions WHERE user_id = ?").bind(s.userId),
    env.DB.prepare("DELETE FROM palco_devices WHERE user_id = ?").bind(s.userId),
    env.DB.prepare("DELETE FROM palco_subscriptions WHERE user_id = ?").bind(s.userId),
    env.DB.prepare("DELETE FROM palco_users WHERE id = ?").bind(s.userId),
  ]);
  return json({ ok: true });
}

// ---------------------------------------------------------------- links de envio e download

function s3(env: Env): AwsClient | null {
  if (!env.R2_ACCOUNT_ID || !env.R2_ACCESS_KEY_ID || !env.R2_SECRET_ACCESS_KEY || !env.R2_BUCKET) return null;
  return new AwsClient({ accessKeyId: env.R2_ACCESS_KEY_ID, secretAccessKey: env.R2_SECRET_ACCESS_KEY, service: "s3", region: "auto" });
}

// Com as credenciais do R2: link direto (S3 pré-assinado). Sem elas (testes): link para este servidor, assinado.
async function signedUrl(env: Env, req: Request, method: "PUT" | "GET", key: string): Promise<string> {
  const client = s3(env);
  if (client) {
    const url = new URL(`https://${env.R2_ACCOUNT_ID}.r2.cloudflarestorage.com/${env.R2_BUCKET}/${key.split("/").map(encodeURIComponent).join("/")}`);
    url.searchParams.set("X-Amz-Expires", String(LINK_TTL));
    const signed = await client.sign(new Request(url, { method }), { aws: { signQuery: true } });
    return signed.url;
  }
  const exp = now() + LINK_TTL;
  const sig = await hmac(env.APP_SECRET, `${method}\n${key}\n${exp}`);
  const base = env.PUBLIC_URL ?? new URL(req.url).origin;
  return `${base}/v1/blob/${key.split("/").map(encodeURIComponent).join("/")}?m=${method}&e=${exp}&s=${sig}`;
}

async function blob(req: Request, env: Env, key: string): Promise<Response> {
  const u = new URL(req.url);
  const m = u.searchParams.get("m");
  const exp = Number(u.searchParams.get("e"));
  if (m !== req.method || !(exp > now()) || u.searchParams.get("s") !== (await hmac(env.APP_SECRET, `${m}\n${key}\n${exp}`)))
    throw new HttpError(403, "link_invalido", "Link vencido ou inválido.");
  if (req.method === "PUT") {
    await env.VS.put(key, req.body);
    return json({ ok: true });
  }
  const obj = await env.VS.get(key);
  if (!obj) throw new HttpError(404, "nao_encontrado", "Arquivo não encontrado.");
  return new Response(obj.body, { headers: { "content-length": String(obj.size), "content-type": "application/octet-stream" } });
}

// ---------------------------------------------------------------- músicas

interface FileIn {
  path: string;
  size: number;
  sha256: string;
}

async function listSongs(env: Env, s: Session): Promise<Response> {
  const { results: songs } = await env.DB.prepare(
    "SELECT id, title, artist, song_key, bpm, total_bytes, status, updated_at FROM palco_songs WHERE user_id = ? ORDER BY title",
  )
    .bind(s.userId)
    .all();
  const { results: files } = await env.DB.prepare(
    "SELECT f.song_id, f.path, f.size, f.sha256 FROM palco_files f JOIN palco_songs s ON s.id = f.song_id WHERE s.user_id = ?",
  )
    .bind(s.userId)
    .all<{ song_id: string; path: string; size: number; sha256: string }>();
  const by = new Map<string, FileIn[]>();
  for (const f of files) (by.get(f.song_id) ?? by.set(f.song_id, []).get(f.song_id)!).push({ path: f.path, size: f.size, sha256: f.sha256 });
  return json({ songs: songs.map((x: any) => ({ ...x, files: by.get(x.id) ?? [] })) });
}

// Começa o envio de um VS: confere o plano e devolve um link de envio por arquivo.
// replace_id: substitui uma música que já está na nuvem (não ocupa outra vaga).
async function createSong(req: Request, env: Env, s: Session): Promise<Response> {
  const b = await body<{ title: string; artist?: string; key?: string; bpm?: number; files: FileIn[]; replace_id?: string }>(req);
  const ent = await entitlement(env, s.userId);
  if (!ent.active || ent.songLimit === 0) throw new HttpError(402, "sem_plano", "Assine um plano da nuvem para enviar músicas.");
  const title = String(b.title ?? "").trim().slice(0, 200);
  if (!title) throw new HttpError(400, "titulo", "Falta o nome da música.");
  if (!Array.isArray(b.files) || b.files.length === 0 || b.files.length > MAX_FILES_PER_SONG)
    throw new HttpError(400, "arquivos", `Uma música tem de 1 a ${MAX_FILES_PER_SONG} arquivos.`);
  const files = b.files.map((f) => {
    const size = Number(f.size);
    if (!Number.isFinite(size) || size < 0) throw new HttpError(400, "tamanho", "Tamanho de arquivo inválido.");
    if (!/^[0-9a-f]{64}$/.test(String(f.sha256))) throw new HttpError(400, "sha256", "Soma de verificação inválida.");
    return { path: safePath(f.path), size, sha256: String(f.sha256) };
  });
  if (new Set(files.map((f) => f.path)).size !== files.length) throw new HttpError(400, "duplicado", "Arquivo repetido.");
  const total = files.reduce((a, f) => a + f.size, 0);
  if (total > MAX_SONG_BYTES) throw new HttpError(413, "grande_demais", "Cada música pode ter no máximo 1,5 GB.");

  let songId = b.replace_id ? String(b.replace_id) : "";
  if (songId) {
    const own = await env.DB.prepare("SELECT id FROM palco_songs WHERE id = ? AND user_id = ?").bind(songId, s.userId).first();
    if (!own) throw new HttpError(404, "nao_encontrada", "Música não encontrada.");
    await deleteSongObjects(env, s.userId, songId);
    await env.DB.batch([
      env.DB.prepare("DELETE FROM palco_files WHERE song_id = ?").bind(songId),
      env.DB.prepare("UPDATE palco_songs SET title = ?, artist = ?, song_key = ?, bpm = ?, total_bytes = ?, status = 'enviando', updated_at = ? WHERE id = ?")
        .bind(title, String(b.artist ?? ""), String(b.key ?? ""), Number(b.bpm) || 0, total, now(), songId),
    ]);
  } else {
    const n = await env.DB.prepare("SELECT COUNT(*)::int AS n FROM palco_songs WHERE user_id = ?").bind(s.userId).first<{ n: number }>();
    if ((n?.n ?? 0) >= ent.songLimit)
      throw new HttpError(409, "limite_musicas", `Seu plano guarda ${ent.songLimit} músicas. Remova uma ou mude de plano.`);
    songId = crypto.randomUUID();
    await env.DB.prepare(
      "INSERT INTO palco_songs (id, user_id, title, artist, song_key, bpm, total_bytes, status, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, 'enviando', ?, ?)",
    )
      .bind(songId, s.userId, title, String(b.artist ?? ""), String(b.key ?? ""), Number(b.bpm) || 0, total, now(), now())
      .run();
  }
  await env.DB.batch(
    files.map((f) => env.DB.prepare("INSERT INTO palco_files (song_id, path, size, sha256) VALUES (?, ?, ?, ?)").bind(songId, f.path, f.size, f.sha256)),
  );
  const uploads = await Promise.all(
    files.map(async (f) => ({ path: f.path, url: await signedUrl(env, req, "PUT", objectKey(s.userId, songId, f.path)) })),
  );
  return json({ id: songId, uploads });
}

// Fim do envio: confere se todos os arquivos chegaram com o tamanho certo.
async function completeSong(env: Env, s: Session, songId: string): Promise<Response> {
  const own = await env.DB.prepare("SELECT id FROM palco_songs WHERE id = ? AND user_id = ?").bind(songId, s.userId).first();
  if (!own) throw new HttpError(404, "nao_encontrada", "Música não encontrada.");
  const { results } = await env.DB.prepare("SELECT path, size FROM palco_files WHERE song_id = ?").bind(songId).all<{ path: string; size: number }>();
  const missing: string[] = [];
  for (const f of results) {
    const head = await env.VS.head(objectKey(s.userId, songId, f.path));
    if (!head || head.size !== f.size) missing.push(f.path);
  }
  if (missing.length) return json({ ok: false, missing }, 409);
  await env.DB.prepare("UPDATE palco_songs SET status = 'pronta', updated_at = ? WHERE id = ?").bind(now(), songId).run();
  return json({ ok: true });
}

async function deleteSongObjects(env: Env, userId: string, songId: string) {
  let cursor: string | undefined;
  do {
    const list = await env.VS.list({ prefix: `${userId}/${songId}/`, cursor });
    if (list.objects.length) await env.VS.delete(list.objects.map((o) => o.key));
    cursor = list.truncated ? list.cursor : undefined;
  } while (cursor);
}

async function deleteSong(env: Env, s: Session, songId: string): Promise<Response> {
  const own = await env.DB.prepare("SELECT id FROM palco_songs WHERE id = ? AND user_id = ?").bind(songId, s.userId).first();
  if (!own) throw new HttpError(404, "nao_encontrada", "Música não encontrada.");
  await deleteSongObjects(env, s.userId, songId);
  await env.DB.batch([
    env.DB.prepare("DELETE FROM palco_files WHERE song_id = ?").bind(songId),
    env.DB.prepare("DELETE FROM palco_songs WHERE id = ?").bind(songId),
  ]);
  return json({ ok: true });
}

// Download para o culto: só com plano em dia e, no celular/tablet, num aparelho liberado.
async function downloadSong(req: Request, env: Env, s: Session, songId: string): Promise<Response> {
  const info = await accountInfo(env, s.userId, s.deviceId);
  if (!info.active) throw new HttpError(402, "sem_plano", "Seu plano da nuvem não está ativo.");
  if (!info.this_device_allowed)
    throw new HttpError(403, "limite_aparelhos", `Capacidade máxima de dispositivos excedida (${info.device_limit}). Remova um dispositivo no site: ${devicesUrl(env, req)}`, {
      url: devicesUrl(env, req),
    });
  const song = await env.DB.prepare("SELECT status FROM palco_songs WHERE id = ? AND user_id = ?").bind(songId, s.userId).first<{ status: string }>();
  if (!song) throw new HttpError(404, "nao_encontrada", "Música não encontrada.");
  if (song.status !== "pronta") throw new HttpError(409, "enviando", "Esta música ainda está sendo enviada.");
  const { results } = await env.DB.prepare("SELECT path, size, sha256 FROM palco_files WHERE song_id = ?").bind(songId).all<FileIn>();
  const files = await Promise.all(
    results.map(async (f) => ({ ...f, url: await signedUrl(env, req, "GET", objectKey(s.userId, songId, f.path)) })),
  );
  return json({ id: songId, files });
}

// ---------------------------------------------------------------- senha, administrador e liberação de acesso

const listEnv = (v?: string) => (v ?? "").split(",").map((e) => e.trim().toLowerCase()).filter(Boolean);
const isAdminEmail = (env: Env, email: string) => listEnv(env.ADMIN_EMAILS).includes(email.toLowerCase());

async function pbkdf2(password: string, saltHex: string): Promise<string> {
  const key = await crypto.subtle.importKey("raw", new TextEncoder().encode(password), "PBKDF2", false, ["deriveBits"]);
  const salt = new Uint8Array(saltHex.match(/../g)!.map((h) => parseInt(h, 16)));
  return hex(await crypto.subtle.deriveBits({ name: "PBKDF2", hash: "SHA-256", salt, iterations: 100000 }, key, 256));
}

const sameText = async (a: string, b: string) => (await sha256(a)) === (await sha256(b));

// Quem pode baixar e usar o Palco: administradores, testadores (CORTESIA_EMAILS) e quem o admin liberou.
async function hasAccess(env: Env, email: string): Promise<boolean> {
  if (isAdminEmail(env, email) || isCortesia(env, email)) return true;
  return !!(await env.DB.prepare("SELECT 1 FROM palco_access WHERE email = ?").bind(email.toLowerCase()).first());
}

// Trava de tentativas erradas: 5 erros seguidos bloqueiam o e-mail por 15 minutos.
async function checkLocked(env: Env, email: string) {
  const f = await env.DB.prepare("SELECT n, until FROM palco_login_fail WHERE email = ?").bind(email).first<{ n: number; until: number }>();
  if (f && f.until > now()) throw new HttpError(429, "bloqueado", "Muitas tentativas erradas. Espere 15 minutos e tente de novo.");
}
async function registerFail(env: Env, email: string) {
  const f = await env.DB.prepare("SELECT n, until FROM palco_login_fail WHERE email = ?").bind(email).first<{ n: number; until: number }>();
  const n = (f && !(f.until > 0 && f.until <= now()) ? f.n : 0) + 1;
  const until = n >= 5 ? now() + 15 * 60 : 0;
  await env.DB.prepare("INSERT INTO palco_login_fail (email, n, until) VALUES (?, ?, ?) ON CONFLICT(email) DO UPDATE SET n = excluded.n, until = excluded.until")
    .bind(email, n, until)
    .run();
}

function webDevice(b: { device_id?: string; device_name?: string; platform?: string }) {
  const platform = String(b.platform ?? "web");
  if (!["windows", "mac", "linux", "ios", "android", "web"].includes(platform)) throw new HttpError(400, "plataforma_invalida", "Plataforma inválida.");
  const deviceId = String(b.device_id ?? "").trim() || `web-${randomHex(12)}`;
  if (!/^[A-Za-z0-9-]{8,64}$/.test(deviceId)) throw new HttpError(400, "aparelho_invalido", "Identificação do aparelho inválida.");
  return { platform, deviceId, name: String(b.device_name ?? (platform === "web" ? "Navegador" : platform)) };
}

async function authRegister(req: Request, env: Env): Promise<Response> {
  const b = await body<{ email: string; password: string; device_id?: string; device_name?: string; platform?: string }>(req);
  const email = normEmail(b.email);
  const password = String(b.password ?? "");
  if (password.length < 8 || password.length > 200) throw new HttpError(400, "senha_curta", "A senha precisa ter pelo menos 8 caracteres.");
  if (isAdminEmail(env, email)) throw new HttpError(403, "email_reservado", "Este e-mail é do administrador: entre com a senha de administrador.");
  const dev = webDevice(b);
  const existing = await env.DB.prepare("SELECT id, pw_hash FROM palco_users WHERE email = ?").bind(email).first<{ id: string; pw_hash: string | null }>();
  if (existing?.pw_hash) throw new HttpError(409, "conta_existe", "Já existe uma conta com este e-mail. Entre com a sua senha.");
  const user = existing ?? (await getOrCreateUser(env, email));
  const salt = randomHex(16);
  await env.DB.prepare("UPDATE palco_users SET pw_hash = ?, pw_salt = ? WHERE id = ?").bind(await pbkdf2(password, salt), salt, user.id).run();
  return openSession(env, req, user.id, dev.deviceId, dev.name, dev.platform);
}

async function authLogin(req: Request, env: Env): Promise<Response> {
  const b = await body<{ email: string; password: string; device_id?: string; device_name?: string; platform?: string }>(req);
  const email = normEmail(b.email);
  const password = String(b.password ?? "");
  const dev = webDevice(b);
  await checkLocked(env, email);
  let ok = false;
  let userId = "";
  if (isAdminEmail(env, email)) {
    // o administrador entra com o e-mail dele e a senha ADMIN_KEY (nada guardado no banco)
    ok = !!env.ADMIN_KEY && (await sameText(password, env.ADMIN_KEY));
    if (ok) userId = (await getOrCreateUser(env, email)).id;
  } else {
    const u = await env.DB.prepare("SELECT id, pw_hash, pw_salt FROM palco_users WHERE email = ?").bind(email).first<{ id: string; pw_hash: string | null; pw_salt: string | null }>();
    if (u?.pw_hash && u.pw_salt) {
      ok = (await pbkdf2(password, u.pw_salt)) === u.pw_hash;
      userId = u.id;
    } else {
      await pbkdf2(password, "00".repeat(16)); // gasta o mesmo tempo, para não revelar quais e-mails existem
    }
  }
  if (!ok) {
    await registerFail(env, email);
    throw new HttpError(401, "senha_errada", "E-mail ou senha incorretos.");
  }
  await env.DB.prepare("DELETE FROM palco_login_fail WHERE email = ?").bind(email).run();
  return openSession(env, req, userId, dev.deviceId, dev.name, dev.platform);
}

async function requireAdmin(env: Env, s: Session) {
  if (!isAdminEmail(env, s.email)) throw new HttpError(403, "sem_permissao", "Só o administrador pode fazer isso.");
}

// Lista de pessoas: quem criou conta e quem foi liberado antes de criar.
async function adminUsers(env: Env, s: Session): Promise<Response> {
  await requireAdmin(env, s);
  const { results } = await env.DB.prepare(
    "SELECT u.email AS email, u.created_at AS created_at, (SELECT MAX(last_seen) FROM palco_sessions WHERE user_id = u.id) AS last_seen, (a.email IS NOT NULL) AS granted, a.granted_at AS granted_at FROM palco_users u LEFT JOIN palco_access a ON a.email = u.email UNION ALL SELECT a.email, 0, NULL, TRUE, a.granted_at FROM palco_access a WHERE a.email NOT IN (SELECT email FROM palco_users) ORDER BY 2 DESC",
  ).all<{ email: string; created_at: number; last_seen: number | null; granted: boolean; granted_at: number | null }>();
  return json({
    users: results.map((r) => ({
      email: r.email,
      created_at: r.created_at,
      last_seen: r.last_seen,
      granted: !!r.granted || isAdminEmail(env, r.email) || isCortesia(env, r.email),
      admin: isAdminEmail(env, r.email),
      sem_conta: Number(r.created_at) === 0,
    })),
  });
}

async function adminAccess(req: Request, env: Env, s: Session): Promise<Response> {
  await requireAdmin(env, s);
  const b = await body<{ email: string; grant: boolean }>(req);
  const email = normEmail(b.email);
  if (b.grant) {
    await env.DB.prepare("INSERT INTO palco_access (email, granted_at, granted_by) VALUES (?, ?, ?) ON CONFLICT(email) DO NOTHING").bind(email, now(), s.email).run();
  } else {
    await env.DB.prepare("DELETE FROM palco_access WHERE email = ?").bind(email).run();
  }
  return json({ ok: true, email, granted: !!b.grant });
}

// O site pede o endereço do instalador; só quem foi liberado recebe.
async function downloadLink(env: Env, s: Session, os: string): Promise<Response> {
  if (!(await hasAccess(env, s.email))) throw new HttpError(403, "sem_acesso", "Seu acesso ainda não foi liberado. Assim que o administrador liberar, o download aparece aqui.");
  const url = os === "windows" ? env.DOWNLOAD_URL_WINDOWS : os === "mac" ? env.DOWNLOAD_URL_MAC : undefined;
  if (os !== "windows" && os !== "mac") throw new HttpError(404, "sistema", "Sistema desconhecido.");
  if (!url) throw new HttpError(503, "download_nao_configurado", "O instalador ainda não foi publicado.");
  return json({ url });
}

// ---------------------------------------------------------------- licença do computador

function b64url(bytes: ArrayBuffer | Uint8Array | string): string {
  const u = typeof bytes === "string" ? new TextEncoder().encode(bytes) : bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = "";
  for (const b of u) bin += String.fromCharCode(b);
  return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

// Texto "chave=valor" assinado com Ed25519: o app confere com a chave pública (sem internet).
async function signLicense(env: Env, fields: Record<string, string | number>): Promise<string> {
  if (!env.LICENSE_PRIVATE_JWK) throw new HttpError(503, "licenca_nao_configurada", "A licença ainda não está configurada no servidor.");
  const payload = Object.entries(fields).map(([k, v]) => `${k}=${v}`).join("\n") + "\n";
  const key = await crypto.subtle.importKey("jwk", JSON.parse(env.LICENSE_PRIVATE_JWK), { name: "Ed25519" }, false, ["sign"]);
  const sig = await crypto.subtle.sign({ name: "Ed25519" }, key, new TextEncoder().encode(payload));
  return `${b64url(payload)}.${b64url(sig)}`;
}

const isCortesia = (env: Env, email: string) =>
  (env.CORTESIA_EMAILS ?? "").split(",").map((e) => e.trim().toLowerCase()).filter(Boolean).includes(email.toLowerCase());

// POST /v1/license: o computador pede (ou renova) a licença. Só computadores que cabem no limite da conta.
async function issueLicense(env: Env, req: Request, s: Session): Promise<Response> {
  const info = await accountInfo(env, s.userId, s.deviceId);
  if (!info.this_device_allowed)
    throw new HttpError(403, "limite_aparelhos", `Capacidade máxima de dispositivos excedida (${info.device_limit}). Desative um computador no site: ${devicesUrl(env, req)}`, {
      url: devicesUrl(env, req),
    });
  const cortesia = isCortesia(env, s.email);
  const pro = cortesia || info.pro || info.access;
  const days = Math.max(1, Math.min(90, parseInt(env.LICENSE_DAYS ?? "30", 10) || 30));
  const t = now();
  const license = await signLicense(env, {
    v: 1,
    email: s.email,
    plano: cortesia || (info.access && !info.pro) ? "cortesia" : info.plan?.id ?? "sem_plano",
    pro: pro ? 1 : 0,
    aparelho: s.deviceId,
    emitida: t,
    vence: t + days * DAY,
  });
  return json({ license, pro, plan: cortesia || (info.access && !info.pro) ? "cortesia" : info.plan?.id ?? null, message: pro ? "" : "Esta conta ainda não tem o Palco Pro. Assine no site." });
}

// ---------------------------------------------------------------- avisos da Kiwify (só registro, por enquanto)

// Guarda o aviso cru (cabeçalhos, endereço e corpo) para conferirmos o formato real antes de liberar planos por ele.
async function kiwifyLog(req: Request, env: Env): Promise<Response> {
  const raw = (await req.text()).slice(0, 20000);
  const headers: Record<string, string> = {};
  for (const [k, v] of req.headers) if (/^(x-kiwify|content-type|user-agent|x-signature|signature)/i.test(k)) headers[k] = v.slice(0, 500);
  const u = new URL(req.url);
  await env.DB.prepare("INSERT INTO palco_webhook_log (id, received_at, source, headers, query, body) VALUES (?, ?, ?, ?, ?, ?)")
    .bind(crypto.randomUUID(), now(), "kiwify", JSON.stringify(headers), u.search.slice(0, 500), raw)
    .run();
  await env.DB.prepare("DELETE FROM palco_webhook_log WHERE id NOT IN (SELECT id FROM palco_webhook_log ORDER BY received_at DESC LIMIT 100)").run();
  return json({ ok: true });
}

async function webhookLog(req: Request, env: Env): Promise<Response> {
  const given = new URL(req.url).searchParams.get("chave") ?? "";
  if (!env.ADMIN_KEY || given.length !== env.ADMIN_KEY.length || (await sha256(given)) !== (await sha256(env.ADMIN_KEY)))
    throw new HttpError(403, "sem_permissao", "Chave inválida.");
  const { results } = await env.DB.prepare("SELECT id, received_at, source, headers, query, body FROM palco_webhook_log ORDER BY received_at DESC LIMIT 20").all();
  return json({ count: results.length, events: results });
}

async function removeDevice(env: Env, s: Session, deviceId: string): Promise<Response> {
  await env.DB.batch([
    env.DB.prepare("DELETE FROM palco_devices WHERE user_id = ? AND id = ?").bind(s.userId, deviceId),
    env.DB.prepare("DELETE FROM palco_sessions WHERE user_id = ? AND device_id = ?").bind(s.userId, deviceId),
  ]);
  return json({ ok: true });
}

// ---------------------------------------------------------------- cobrança (Asaas)

async function asaas(env: Env, method: string, path: string, data?: unknown): Promise<any> {
  if (!env.ASAAS_API_KEY) throw new HttpError(503, "cobranca_nao_configurada", "Cobrança ainda não configurada.");
  const r = await fetch(`${env.ASAAS_BASE_URL ?? "https://api-sandbox.asaas.com/v3"}${path}`, {
    method,
    headers: { access_token: env.ASAAS_API_KEY, "content-type": "application/json", "user-agent": "palco-nuvem" },
    body: data ? JSON.stringify(data) : undefined,
  });
  const out = await r.json().catch(() => ({}));
  if (!r.ok) throw new HttpError(502, "asaas", (out as any)?.errors?.[0]?.description ?? "Falha na cobrança.");
  return out;
}

// Assinar ou mudar de plano: cria a assinatura no Asaas e devolve o link da fatura (Pix ou cartão).
async function checkout(req: Request, env: Env, s: Session): Promise<Response> {
  const b = await body<{ plan: string; period: "mensal" | "anual"; extra_devices?: number; name?: string; cpf?: string }>(req);
  const plan = findPlan(b.plan);
  if (!plan) throw new HttpError(400, "plano", "Plano inválido.");
  if (b.period !== "mensal" && b.period !== "anual") throw new HttpError(400, "periodo", "Escolha mensal ou anual.");
  const extra = Math.max(0, Math.min(MAX_DEVICES - plan.devices, Math.floor(Number(b.extra_devices) || 0)));
  const value = priceCents(plan, b.period, extra) / 100;

  const user = await env.DB.prepare("SELECT email, asaas_customer_id FROM palco_users WHERE id = ?").bind(s.userId).first<{
    email: string;
    asaas_customer_id: string | null;
  }>();
  let customer = user?.asaas_customer_id;
  if (!customer) {
    const cpf = String(b.cpf ?? "").replace(/\D/g, "");
    if (cpf.length !== 11 && cpf.length !== 14) throw new HttpError(400, "cpf", "Informe o CPF ou CNPJ para a nota da cobrança.");
    const c = await asaas(env, "POST", "/customers", { name: String(b.name ?? user?.email), email: user?.email, cpfCnpj: cpf, externalReference: s.userId });
    customer = c.id as string;
    await env.DB.prepare("UPDATE palco_users SET asaas_customer_id = ? WHERE id = ?").bind(customer, s.userId).run();
  }
  const old = await env.DB.prepare("SELECT asaas_subscription_id FROM palco_subscriptions WHERE user_id = ?").bind(s.userId).first<{ asaas_subscription_id: string | null }>();
  if (old?.asaas_subscription_id) await asaas(env, "DELETE", `/subscriptions/${old.asaas_subscription_id}`).catch(() => null);

  const today = new Date().toISOString().slice(0, 10);
  const sub = await asaas(env, "POST", "/subscriptions", {
    customer,
    billingType: "UNDEFINED",  // a pessoa escolhe Pix, boleto ou cartão na fatura
    value,
    nextDueDate: today,
    cycle: b.period === "anual" ? "YEARLY" : "MONTHLY",
    description: `${plan.name} (${b.period})${extra ? ` + ${extra} aparelho(s)` : ""}`,
    externalReference: s.userId,
  });
  // O plano novo vale quando o pagamento cair; até lá, o anterior segue até a data paga.
  await env.DB.prepare(
    `INSERT INTO palco_subscriptions (user_id, plan, period, extra_devices, status, paid_until, asaas_subscription_id, updated_at)
     VALUES (?, ?, ?, ?, 'pendente', 0, ?, ?)
     ON CONFLICT(user_id) DO UPDATE SET plan = excluded.plan, period = excluded.period, extra_devices = excluded.extra_devices,
       status = CASE WHEN subscriptions.paid_until > ? THEN subscriptions.status ELSE 'pendente' END,
       asaas_subscription_id = excluded.asaas_subscription_id, updated_at = excluded.updated_at`,
  )
    .bind(s.userId, plan.id, b.period, extra, sub.id, now(), now())
    .run();
  const payments = await asaas(env, "GET", `/subscriptions/${sub.id}/payments`);
  return json({ subscription_id: sub.id, value, invoice_url: payments?.data?.[0]?.invoiceUrl ?? null });
}

// Avisos do Asaas: pagamento confirmado libera até a próxima cobrança (+ tolerância); cancelamento encerra.
async function asaasWebhook(req: Request, env: Env): Promise<Response> {
  if (!env.ASAAS_WEBHOOK_TOKEN || req.headers.get("asaas-access-token") !== env.ASAAS_WEBHOOK_TOKEN)
    throw new HttpError(401, "webhook", "Token do webhook inválido.");
  const ev = await body<{ event: string; payment?: any; subscription?: any }>(req);
  const subId: string | undefined = ev.payment?.subscription ?? ev.subscription?.id;
  if (!subId) return json({ ok: true, ignored: true });
  const row = await env.DB.prepare("SELECT user_id, period FROM palco_subscriptions WHERE asaas_subscription_id = ?").bind(subId).first<{
    user_id: string;
    period: string;
  }>();
  if (!row) return json({ ok: true, ignored: true });
  if (ev.event === "PAYMENT_CONFIRMED" || ev.event === "PAYMENT_RECEIVED") {
    const due = Date.parse(ev.payment?.dueDate ?? "") / 1000 || now();
    const until = due + (row.period === "anual" ? 366 : 31) * DAY;
    await env.DB.prepare("UPDATE palco_subscriptions SET status = 'ativa', paid_until = GREATEST(paid_until, ?), updated_at = ? WHERE asaas_subscription_id = ?")
      .bind(until, now(), subId)
      .run();
  } else if (ev.event === "PAYMENT_OVERDUE") {
    await env.DB.prepare("UPDATE palco_subscriptions SET status = 'atrasada', updated_at = ? WHERE asaas_subscription_id = ?").bind(now(), subId).run();
  } else if (ev.event === "SUBSCRIPTION_DELETED" || ev.event === "SUBSCRIPTION_INACTIVATED") {
    await env.DB.prepare("UPDATE palco_subscriptions SET status = 'cancelada', updated_at = ? WHERE asaas_subscription_id = ?").bind(now(), subId).run();
  }
  return json({ ok: true });
}

// ---------------------------------------------------------------- rotas

async function route(req: Request, env: Env): Promise<Response> {
  const url = new URL(req.url);
  const p = url.pathname.replace(/\/+$/, "");
  const m = req.method;
  if (m === "OPTIONS")
    return new Response(null, {
      headers: {
        "access-control-allow-origin": "*",
        "access-control-allow-methods": "GET, POST, PUT, DELETE",
        "access-control-allow-headers": "authorization, content-type",
      },
    });

  if ((p === "/dispositivos" || p === "") && m === "GET")
    return new Response(DEVICES_PAGE, { headers: { "content-type": "text/html; charset=utf-8" } });
  if (p === "/v1/plans" && m === "GET") return json({ plans: PLANS, extra_device: EXTRA_DEVICE, max_devices: MAX_DEVICES });
  if (p === "/v1/auth/code" && m === "POST") return authCode(req, env);
  if (p === "/v1/auth/verify" && m === "POST") return authVerify(req, env);
  if (p === "/v1/auth/register" && m === "POST") return authRegister(req, env);
  if (p === "/v1/auth/login" && m === "POST") return authLogin(req, env);
  if (p === "/v1/webhooks/asaas" && m === "POST") return asaasWebhook(req, env);
  if (p === "/v1/webhooks/kiwify" && m === "POST") return kiwifyLog(req, env);
  if (p === "/v1/admin/webhook-log" && m === "GET") return webhookLog(req, env);
  if (p.startsWith("/v1/blob/") && (m === "GET" || m === "PUT"))
    return blob(req, env, p.slice("/v1/blob/".length).split("/").map(decodeURIComponent).join("/"));

  const s = await auth(req, env);
  if (p === "/v1/me" && m === "GET") return json(await accountInfo(env, s.userId, s.deviceId));
  if (p === "/v1/me" && m === "DELETE") return deleteAccount(env, s);
  if (p === "/v1/logout" && m === "POST") {
    await env.DB.prepare("DELETE FROM palco_sessions WHERE token_hash = ?").bind(await sha256((req.headers.get("authorization") ?? "").slice(7).trim())).run();
    return json({ ok: true });
  }
  if (p === "/v1/license" && m === "POST") return issueLicense(env, req, s);
  if (p === "/v1/admin/users" && m === "GET") return adminUsers(env, s);
  if (p === "/v1/admin/access" && m === "POST") return adminAccess(req, env, s);
  let dl: RegExpMatchArray | null;
  if ((dl = p.match(/^\/v1\/download\/([a-z]+)$/)) && m === "GET") return downloadLink(env, s, dl[1]);
  if (p === "/v1/checkout" && m === "POST") return checkout(req, env, s);
  if (p === "/v1/songs" && m === "GET") return listSongs(env, s);
  if (p === "/v1/songs" && m === "POST") return createSong(req, env, s);
  let r: RegExpMatchArray | null;
  if ((r = p.match(/^\/v1\/songs\/([0-9a-f-]{36})\/complete$/)) && m === "POST") return completeSong(env, s, r[1]);
  if ((r = p.match(/^\/v1\/songs\/([0-9a-f-]{36})\/download$/)) && m === "GET") return downloadSong(req, env, s, r[1]);
  if ((r = p.match(/^\/v1\/songs\/([0-9a-f-]{36})$/)) && m === "DELETE") return deleteSong(env, s, r[1]);
  if ((r = p.match(/^\/v1\/devices\/([A-Za-z0-9-]{8,64})$/)) && m === "DELETE") return removeDevice(env, s, r[1]);
  throw new HttpError(404, "rota", "Rota não encontrada.");
}

export default {
  async fetch(req: Request, env: Env): Promise<Response> {
    try {
      return await route(req, env);
    } catch (e) {
      if (e instanceof HttpError) return json({ error: e.code, message: e.message, ...e.extra }, e.status);
      console.error(e);
      return json({ error: "interno", message: "Erro no servidor." }, 500);
    }
  },
};
