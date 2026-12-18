// Conta do Palco no site: entrar, criar conta, ver se o acesso foi liberado, baixar e (admin) liberar pessoas.
// O token da sessão fica só neste navegador (localStorage). A API é a mesma do site: /v1/...
(() => {
  const KEY = 'palco_token';
  const get = () => localStorage.getItem(KEY) || '';
  const set = (t) => (t ? localStorage.setItem(KEY, t) : localStorage.removeItem(KEY));

  async function api(method, path, body) {
    const h = { 'content-type': 'application/json' };
    if (get()) h.authorization = 'Bearer ' + get();
    let r;
    try {
      r = await fetch(path, { method, headers: h, body: body ? JSON.stringify(body) : undefined });
    } catch (e) {
      return { status: 0, data: { message: 'Sem conexão. Confira a internet e tente de novo.' } };
    }
    const data = await r.json().catch(() => ({}));
    if (r.status === 401 && get() && path !== '/v1/auth/login') set('');
    return { status: r.status, data };
  }

  async function me() {
    if (!get()) return null;
    const r = await api('GET', '/v1/me');
    return r.status === 200 ? r.data : null;
  }

  async function enter(kind, email, password) {
    const r = await api('POST', kind === 'register' ? '/v1/auth/register' : '/v1/auth/login', { email, password });
    if (r.status === 200 && r.data.token) set(r.data.token);
    return r;
  }

  const logout = async () => {
    await api('POST', '/v1/logout');
    set('');
  };

  window.PalcoConta = { api, me, enter, logout, token: get };
})();
