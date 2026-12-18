// Nuvem do Palco no Netlify: uma Function que atende /v1/* e /dispositivos.
import pg from "pg";
import type { Config, Context } from "@netlify/functions";
import { ensureSchema, makeDb, noStore, type Query } from "../../src/db";
import handler, { type Env } from "../../src/index";

let query: Query | null = null;

// Banco: Postgres do Supabase, pela variável DATABASE_URL (use o endereço "Transaction pooler", porta 6543).
let pool: pg.Pool | null = null;

function getQuery(): Query {
  if (query) return query;
  const url = process.env.DATABASE_URL;
  if (!url) throw new Error("Banco não configurado: falta a variável DATABASE_URL.");
  pool = new pg.Pool({ connectionString: url, max: 3, ssl: { rejectUnauthorized: false } });
  const p = pool;
  query = async (text, params) => (await p.query(text, params as unknown[])).rows as Record<string, unknown>[];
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
