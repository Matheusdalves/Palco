// Servidor local para ver o site com a nuvem funcionando (banco em memória, nada é salvo).
// Uso: npm run dev   -> http://127.0.0.1:8888   (admin: admin@palco.test / senha-do-admin)
import http from "node:http";
import { readFile } from "node:fs/promises";
import { extname, join, normalize } from "node:path";
import { PGlite } from "@electric-sql/pglite";
import { ensureSchema, makeDb } from "../src/db.ts";
import * as mod from "../src/index.ts";
const handler = mod.default?.fetch ? mod.default : mod.default.default;
const pg = new PGlite();
const query = async (t, p) => (await pg.query(t, p)).rows;
await ensureSchema(query);
const env = {
  DB: makeDb(query), VS: {}, ENVIRONMENT: "dev", APP_SECRET: "dev",
  ADMIN_EMAILS: "admin@palco.test", ADMIN_KEY: "senha-do-admin",
  DOWNLOAD_URL_WINDOWS: "https://exemplo.test/Palco-Setup.exe", DOWNLOAD_URL_MAC: "https://exemplo.test/Palco.dmg",
};
const site = new URL("../../site/", import.meta.url).pathname;
const types = { ".html": "text/html; charset=utf-8", ".css": "text/css", ".js": "text/javascript", ".png": "image/png", ".jpg": "image/jpeg", ".svg": "image/svg+xml" };
http.createServer(async (req, res) => {
  const u = new URL(req.url, "http://x");
  if (u.pathname.startsWith("/v1/") || u.pathname === "/dispositivos") {
    const body = ["GET", "HEAD"].includes(req.method) ? undefined : Buffer.concat(await req.toArray());
    const r = await handler.fetch(new Request("http://127.0.0.1:8888" + req.url, { method: req.method, headers: req.headers, body }), env);
    res.writeHead(r.status, Object.fromEntries(r.headers));
    return res.end(Buffer.from(await r.arrayBuffer()));
  }
  let p = normalize(u.pathname).replace(/^(\.\.[/\\])+/, "");
  if (p.endsWith("/")) p += "index.html";
  try {
    const data = await readFile(join(site, p));
    res.writeHead(200, { "content-type": types[extname(p)] ?? "application/octet-stream" });
    res.end(data);
  } catch {
    res.writeHead(404);
    res.end("404");
  }
}).listen(8888, "127.0.0.1", () => console.log("http://127.0.0.1:8888"));
