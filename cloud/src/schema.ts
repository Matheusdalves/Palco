// Banco da Nuvem do Palco (Postgres: Supabase). Tabelas com prefixo palco_ para não esbarrar em outras do mesmo projeto. Criado sozinho na primeira chamada (CREATE IF NOT EXISTS).
// Horários em segundos Unix e tamanhos em bytes ficam em DOUBLE PRECISION (o driver devolve número, não texto).
export const SCHEMA = `
-- Nuvem do Palco: banco de dados (Postgres: Supabase). Tabelas com prefixo palco_ para não esbarrar em outras do mesmo projeto.
CREATE TABLE IF NOT EXISTS palco_users (
  id TEXT PRIMARY KEY,
  email TEXT NOT NULL UNIQUE,
  asaas_customer_id TEXT,
  created_at DOUBLE PRECISION NOT NULL
);

-- Código de 6 dígitos enviado por e-mail (login sem senha). Guardado só o hash.
CREATE TABLE IF NOT EXISTS palco_codes (
  email TEXT PRIMARY KEY,
  code_hash TEXT NOT NULL,
  expires_at DOUBLE PRECISION NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0
);

-- Sessões: o token fica no aparelho; aqui só o hash.
CREATE TABLE IF NOT EXISTS palco_sessions (
  token_hash TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  device_id TEXT NOT NULL,
  created_at DOUBLE PRECISION NOT NULL,
  last_seen DOUBLE PRECISION NOT NULL
);
CREATE INDEX IF NOT EXISTS palco_sessions_user ON palco_sessions(user_id);

-- Aparelhos da conta. Só celular/tablet (ios, android) contam no limite do plano.
CREATE TABLE IF NOT EXISTS palco_devices (
  user_id TEXT NOT NULL,
  id TEXT NOT NULL,
  name TEXT NOT NULL,
  platform TEXT NOT NULL,
  created_at DOUBLE PRECISION NOT NULL,
  last_seen DOUBLE PRECISION NOT NULL,
  PRIMARY KEY (user_id, id)
);

-- Assinatura da nuvem (uma por conta).
CREATE TABLE IF NOT EXISTS palco_subscriptions (
  user_id TEXT PRIMARY KEY,
  plan TEXT NOT NULL,              -- nuvem20 | nuvem50 | nuvem100
  period TEXT NOT NULL,            -- mensal | anual
  extra_devices INTEGER NOT NULL DEFAULT 0,
  status TEXT NOT NULL,            -- pendente | ativa | atrasada | cancelada
  paid_until DOUBLE PRECISION NOT NULL DEFAULT 0,
  asaas_subscription_id TEXT UNIQUE,
  updated_at DOUBLE PRECISION NOT NULL
);

-- Músicas (VS) na nuvem: um .palco + os stems.
CREATE TABLE IF NOT EXISTS palco_songs (
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  title TEXT NOT NULL,
  artist TEXT NOT NULL DEFAULT '',
  song_key TEXT NOT NULL DEFAULT '',
  bpm DOUBLE PRECISION NOT NULL DEFAULT 0,
  total_bytes DOUBLE PRECISION NOT NULL,
  status TEXT NOT NULL,            -- enviando | pronta
  created_at DOUBLE PRECISION NOT NULL,
  updated_at DOUBLE PRECISION NOT NULL
);
CREATE INDEX IF NOT EXISTS palco_songs_user ON palco_songs(user_id);

CREATE TABLE IF NOT EXISTS palco_files (
  song_id TEXT NOT NULL,
  path TEXT NOT NULL,              -- caminho relativo dentro da pasta do VS
  size DOUBLE PRECISION NOT NULL,
  sha256 TEXT NOT NULL,
  PRIMARY KEY (song_id, path)
);

-- Avisos recebidos da Kiwify (guardados crus; só os últimos 100). Servem para conferir o formato real.
CREATE TABLE IF NOT EXISTS palco_webhook_log (
  id TEXT PRIMARY KEY,
  received_at DOUBLE PRECISION NOT NULL,
  source TEXT NOT NULL,
  headers TEXT NOT NULL,
  query TEXT NOT NULL,
  body TEXT NOT NULL
);

-- Login por senha no site (PBKDF2). O admin não tem senha guardada: a senha dele é a variável ADMIN_KEY.
ALTER TABLE palco_users ADD COLUMN IF NOT EXISTS pw_hash TEXT;
ALTER TABLE palco_users ADD COLUMN IF NOT EXISTS pw_salt TEXT;

-- Quem o admin liberou para baixar e usar o Palco (por e-mail, pode ser liberado antes de a pessoa criar a conta).
CREATE TABLE IF NOT EXISTS palco_access (
  email TEXT PRIMARY KEY,
  granted_at DOUBLE PRECISION NOT NULL,
  granted_by TEXT NOT NULL
);

-- Tentativas erradas de senha (trava 15 minutos depois de 5).
CREATE TABLE IF NOT EXISTS palco_login_fail (
  email TEXT PRIMARY KEY,
  n INTEGER NOT NULL,
  until DOUBLE PRECISION NOT NULL
);

-- Segurança: o Supabase abre as tabelas por uma API pública; sem regras (RLS ligado e nenhuma política), só esta conexão direta enxerga os dados.
ALTER TABLE palco_users ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_codes ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_sessions ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_devices ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_subscriptions ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_songs ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_files ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_webhook_log ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_access ENABLE ROW LEVEL SECURITY;
ALTER TABLE palco_login_fail ENABLE ROW LEVEL SECURITY;
`;
