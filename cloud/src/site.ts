// Página "Meus dispositivos" do site do Palco: o cliente entra com o e-mail (código) e vê/remove
// os aparelhos que usam a conta. O app manda para cá quando a capacidade máxima é excedida.
export const DEVICES_PAGE = `<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Palco · Meus dispositivos</title>
<style>
  :root { --bg:#0f1318; --card:#171d24; --line:#2b333e; --text:#e8edf2; --muted:#8d99a6; --accent:#3ecf8e; --danger:#ef5b5b; }
  * { box-sizing: border-box; }
  body { margin:0; background:var(--bg); color:var(--text); font:16px/1.5 -apple-system, "Segoe UI", Inter, Roboto, sans-serif; }
  main { max-width:640px; margin:0 auto; padding:40px 20px; }
  h1 { font-size:26px; margin:0 0 4px; }
  p.sub { color:var(--muted); margin:0 0 28px; }
  .card { background:var(--card); border:1px solid var(--line); border-radius:14px; padding:20px; margin-bottom:16px; }
  label { display:block; color:var(--muted); font-size:14px; margin-bottom:6px; }
  input { width:100%; padding:12px 14px; border-radius:10px; border:1px solid var(--line); background:#0c1014; color:var(--text); font-size:16px; }
  button { padding:12px 18px; border:0; border-radius:10px; font-size:15px; font-weight:600; cursor:pointer; background:var(--accent); color:#06140d; }
  button.ghost { background:transparent; color:var(--muted); border:1px solid var(--line); }
  button.remove { background:transparent; color:var(--danger); border:1px solid #5a2a2a; padding:8px 14px; }
  button:disabled { opacity:.5; cursor:default; }
  .row { display:flex; gap:10px; margin-top:12px; }
  .dev { display:flex; align-items:center; gap:14px; padding:14px 0; border-top:1px solid var(--line); }
  .dev:first-child { border-top:0; }
  .dev .ico { width:40px; height:40px; border-radius:10px; background:#0c1014; display:grid; place-items:center; font-size:20px; }
  .dev .info { flex:1; }
  .dev .name { font-weight:600; }
  .dev .meta { color:var(--muted); font-size:14px; }
  .tag { font-size:12px; padding:2px 8px; border-radius:20px; margin-left:6px; }
  .tag.ok { background:#123526; color:var(--accent); }
  .tag.off { background:#3a1d1d; color:var(--danger); }
  .bar { height:8px; background:#0c1014; border-radius:8px; overflow:hidden; margin:10px 0 4px; }
  .bar span { display:block; height:100%; background:var(--accent); }
  .msg { color:var(--danger); min-height:22px; margin-top:10px; font-size:14px; }
  .hidden { display:none; }
</style>
</head>
<body>
<main>
  <h1>Meus dispositivos</h1>
  <p class="sub">Veja onde o Palco está usando a sua conta e remova o que não usa mais.</p>

  <section id="login" class="card">
    <div id="step-email">
      <label for="email">Seu e-mail</label>
      <input id="email" type="email" autocomplete="email" placeholder="voce@exemplo.com">
      <div class="row"><button id="send">Receber código</button></div>
    </div>
    <div id="step-code" class="hidden">
      <label for="code">Código de 6 dígitos enviado para <b id="email-shown"></b></label>
      <input id="code" inputmode="numeric" maxlength="6" placeholder="000000">
      <div class="row"><button id="verify">Entrar</button><button class="ghost" id="back">Trocar e-mail</button></div>
    </div>
    <div class="msg" id="login-msg"></div>
  </section>

  <section id="panel" class="hidden">
    <div class="card">
      <div id="plan"></div>
      <div class="bar"><span id="bar"></span></div>
      <div class="meta" id="usage" style="color:var(--muted);font-size:14px"></div>
    </div>
    <div class="card" id="devices"></div>
    <div class="msg" id="panel-msg"></div>
    <div class="row"><button class="ghost" id="logout">Sair</button></div>
  </section>
</main>
<script>
const $ = (id) => document.getElementById(id);
const api = async (method, path, body) => {
  const t = localStorage.getItem("palco_token");
  const r = await fetch(path, { method, headers: { "content-type": "application/json", ...(t ? { authorization: "Bearer " + t } : {}) }, body: body ? JSON.stringify(body) : undefined });
  const data = await r.json().catch(() => ({}));
  if (!r.ok) throw Object.assign(new Error(data.message || "Erro"), { status: r.status });
  return data;
};
let webId = localStorage.getItem("palco_web_id");
if (!webId) { webId = "web-" + crypto.randomUUID(); localStorage.setItem("palco_web_id", webId); }
const icons = { windows: "🖥️", mac: "💻", linux: "🖥️", ios: "📱", android: "📱", web: "🌐" };
const names = { windows: "Windows", mac: "Mac", linux: "Linux", ios: "iPhone / iPad", android: "Android", web: "Site" };
const when = (s) => new Date(s * 1000).toLocaleString("pt-BR", { dateStyle: "short", timeStyle: "short" });

$("send").onclick = async () => {
  $("login-msg").textContent = "";
  try {
    const email = $("email").value.trim();
    const r = await api("POST", "/v1/auth/code", { email });
    $("email-shown").textContent = email;
    $("step-email").classList.add("hidden"); $("step-code").classList.remove("hidden");
    if (r.dev_code) $("code").value = r.dev_code;  // só no servidor de testes
    $("code").focus();
  } catch (e) { $("login-msg").textContent = e.message; }
};
$("back").onclick = () => { $("step-code").classList.add("hidden"); $("step-email").classList.remove("hidden"); };
$("verify").onclick = async () => {
  $("login-msg").textContent = "";
  try {
    const r = await api("POST", "/v1/auth/verify", { email: $("email").value.trim(), code: $("code").value.trim(), device_id: webId, device_name: "Site", platform: "web" });
    localStorage.setItem("palco_token", r.token);
    show();
  } catch (e) { $("login-msg").textContent = e.message; }
};
$("logout").onclick = async () => { try { await api("POST", "/v1/logout"); } catch {} localStorage.removeItem("palco_token"); location.reload(); };

async function show() {
  let me;
  try { me = await api("GET", "/v1/me"); } catch (e) { localStorage.removeItem("palco_token"); return; }
  $("login").classList.add("hidden"); $("panel").classList.remove("hidden");
  const devs = me.devices.filter((d) => d.counts);
  $("plan").innerHTML = "<b>" + (me.plan ? me.plan.name : "Sem plano ativo") + "</b> · " + me.email;
  $("usage").textContent = devs.length + " de " + me.device_limit + " dispositivos em uso";
  $("bar").style.width = Math.min(100, (100 * devs.length) / Math.max(1, me.device_limit)) + "%";
  const box = $("devices");
  box.innerHTML = devs.length ? "" : '<div class="meta" style="color:var(--muted)">Nenhum dispositivo ainda. Entre no Palco pelo computador, celular ou tablet.</div>';
  for (const d of devs) {
    const row = document.createElement("div"); row.className = "dev";
    row.innerHTML = '<div class="ico"></div><div class="info"><div class="name"></div><div class="meta"></div></div>';
    row.querySelector(".ico").textContent = icons[d.platform] || "•";
    const n = row.querySelector(".name"); n.textContent = d.name;
    const tag = document.createElement("span"); tag.className = "tag " + (d.allowed ? "ok" : "off"); tag.textContent = d.allowed ? "liberado" : "bloqueado";
    n.appendChild(tag);
    row.querySelector(".meta").textContent = (names[d.platform] || d.platform) + " · último uso " + when(d.last_seen);
    const b = document.createElement("button"); b.className = "remove"; b.textContent = "Remover";
    b.onclick = async () => {
      if (!confirm('Remover "' + d.name + '"? Esse aparelho sai da conta e precisa entrar de novo.')) return;
      b.disabled = true;
      try { await api("DELETE", "/v1/devices/" + encodeURIComponent(d.id)); show(); }
      catch (e) { $("panel-msg").textContent = e.message; b.disabled = false; }
    };
    row.appendChild(b); box.appendChild(row);
  }
}
if (localStorage.getItem("palco_token")) show();
</script>
</body>
</html>`;
