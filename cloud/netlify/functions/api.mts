// Nuvem do Palco no Netlify: uma Function que atende /v1/* e /dispositivos.
import { getDatabase } from "@netlify/database";
import type { Config, Context } from "@netlify/functions";
import { ensureSchema, makeDb, noStore, type Query } from "../../src/db";
import handler, { type Env } from "../../src/index";

let query: Query | null = null;

// Banco: Netlify Database (Postgres). O Netlify cria o banco no deploy e entrega a conexão sozinho.
function getQuery(): Query {
  if (query) return query;
  const db = getDatabase();
  query = async (text, params) => (await db.pool.query(text, params as unknown[])).rows as Record<string, unknown>[];
  return query;
}

const ENV_KEYS = [
  "ENVIRONMENT", "APP_SECRET", "PUBLIC_URL", "DEVICES_URL", "R2_ACCOUNT_ID", "R2_BUCKET", "R2_ACCESS_KEY_ID", "R2_SECRET_ACCESS_KEY",
  "RESEND_API_KEY", "EMAIL_FROM", "ASAAS_API_KEY", "ASAAS_BASE_URL", "ASAAS_WEBHOOK_TOKEN", "LICENSE_PRIVATE_JWK", "LICENSE_DAYS", "CORTESIA_EMAILS", "ADMIN_KEY", "ADMIN_EMAILS", "DOWNLOAD_URL_WINDOWS", "DOWNLOAD_URL_MAC",
] as const;

export default async (req: Request, _ctx: Context): Promise<Response> => {
  const env = { DB: makeDb(getQuery()), VS: noStore } as Env;
  for (const k of ENV_KEYS) (env as unknown as Record<string, string | undefined>)[k] = process.env[k];
  env.ENVIRONMENT ??= "producao";
  await ensureSchema(getQuery());
  return handler.fetch(req, env);
};

export const config: Config = { path: ["/v1/*", "/dispositivos"] };
