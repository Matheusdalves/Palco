// Camada fina de banco: a mesma interface do D1 (prepare/bind/first/all/run/batch) sobre Postgres.
// Em produção o `query` vem do Postgres do Supabase (driver pg); nos testes, de um Postgres em memória (PGlite).
import { SCHEMA } from "./schema";

export type Query = (text: string, params: unknown[]) => Promise<Record<string, unknown>[]>;

export interface Stmt {
  bind(...v: unknown[]): Stmt;
  first<T = Record<string, unknown>>(): Promise<T | null>;
  all<T = Record<string, unknown>>(): Promise<{ results: T[] }>;
  run(): Promise<void>;
}
export interface Db {
  prepare(sql: string): Stmt;
  batch(stmts: Stmt[]): Promise<void>;
}

// Arquivos das músicas (stems). No Netlify os links vão direto para um armazenamento S3 (R2_*), não passam por aqui.
export interface ObjectStore {
  put(key: string, body: ReadableStream | ArrayBuffer | string | null): Promise<unknown>;
  get(key: string): Promise<{ body: ReadableStream; size: number } | null>;
  head(key: string): Promise<{ size: number } | null>;
  list(opts: { prefix: string; cursor?: string }): Promise<{ objects: { key: string }[]; truncated?: boolean; cursor?: string }>;
  delete(keys: string | string[]): Promise<void>;
}

// "?" -> "$1", "$2"...
const toPg = (sql: string) => {
  let n = 0;
  return sql.replace(/\?/g, () => `$${++n}`);
};

class Prepared implements Stmt {
  params: unknown[] = [];
  constructor(private q: Query, readonly sql: string) {}
  bind(...v: unknown[]) {
    this.params = v;
    return this;
  }
  exec() {
    return this.q(toPg(this.sql), this.params);
  }
  async first<T>() {
    const rows = await this.exec();
    return (rows[0] as T) ?? null;
  }
  async all<T>() {
    return { results: (await this.exec()) as T[] };
  }
  async run() {
    await this.exec();
  }
}

export function makeDb(query: Query): Db {
  return {
    prepare: (sql) => new Prepared(query, sql),
    // Em sequência (as operações em lote daqui são apagar/atualizar, que podem ser repetidas sem estrago).
    async batch(stmts) {
      for (const s of stmts) await (s as Prepared).exec();
    },
  };
}

let ready: Promise<void> | null = null;
export function ensureSchema(query: Query): Promise<void> {
  ready ??= (async () => {
    for (const stmt of SCHEMA.replace(/--.*$/gm, "").split(";").map((s) => s.trim()).filter(Boolean)) await query(stmt, []);
  })().catch((e) => {
    ready = null;
    throw e;
  });
  return ready;
}

export const noStore: ObjectStore = {
  async put() {
    throw new Error("armazenamento_nao_configurado");
  },
  async get() {
    throw new Error("armazenamento_nao_configurado");
  },
  async head() {
    throw new Error("armazenamento_nao_configurado");
  },
  async list() {
    return { objects: [] };
  },
  async delete() {},
};
