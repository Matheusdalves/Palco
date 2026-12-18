# Nuvem do Palco

Servidor do login, da licença do computador, dos planos e dos aparelhos do Palco.
Roda no **Netlify** (Function) com banco **Postgres no Supabase** e sobe sozinho a cada push no GitHub.
**Os preços em `src/plans.ts` seguem os aprovados pelo Matheus em 16/12/2026.**

## O que faz
- Login sem senha: código de 6 dígitos por e-mail (`/v1/auth/code`, `/v1/auth/verify`).
- **Licença do computador (tipo Waves):** `POST /v1/license` devolve uma licença assinada (Ed25519) presa a este computador, que vale 30 dias sem internet; o app confere a assinatura sozinho e renova quando tem rede. Cada computador ocupa uma das 3 vagas da conta; "Desativar este computador" (no app) ou "Meus dispositivos" (no site) libera a vaga.
- Planos e aparelhos: celular, tablet e computador contam no limite; o site não conta.
- Envio dos VS (`POST /v1/songs`) e download no celular/tablet: precisam de um armazenamento S3 (variáveis `R2_*`). **Ainda não ligado no Netlify**; sem isso essas rotas não funcionam. Login e licença não dependem disso.
- Cobrança pelo Asaas (Pix, boleto ou cartão): `POST /v1/checkout` e o webhook `/v1/webhooks/asaas`.
- Excluir a conta pelo app (`DELETE /v1/me`), exigência da Apple.

## Acesso liberado pelo administrador (fase de ensaio)
- A pessoa cria a conta no site (`conta.html`, e-mail e senha) e fica **aguardando**; sem liberação não baixa e o app não recebe o Palco Pro.
- O administrador entra em `conta.html` com o e-mail de `ADMIN_EMAILS` e a senha `ADMIN_KEY` e abre `admin.html`: lista de pessoas com **Liberar** e **Remover acesso** (também dá para liberar um e-mail antes de a pessoa criar a conta).
- A licença do app (`POST /v1/license`) vale `pro` para quem foi liberado. 5 senhas erradas travam o e-mail por 15 minutos.
- O botão Baixar devolve `DOWNLOAD_URL_WINDOWS` / `DOWNLOAD_URL_MAC` só para quem foi liberado. **Atenção:** enquanto o instalador estiver numa Release pública do GitHub, quem souber o endereço baixa sem passar pelo site; para fechar de verdade é preciso hospedar o instalador num lugar privado.
- Local: `npm run dev` abre o site com a nuvem em http://127.0.0.1:8888 (admin: `admin@palco.test` / `senha-do-admin`).

## Testar no computador (sem conta em lugar nenhum)
```
cd cloud
npm install
npm test        # Postgres em memória (PGlite): TODOS OS TESTES PASSARAM
# com um Postgres de verdade: E2E_DATABASE_URL=postgres://... npm test
npm run typecheck
```

## Publicar no Netlify (uma vez)
1. **Projeto único:** o `netlify.toml` da raiz já publica o site (`site/`) e esta nuvem na mesma URL (projeto `palco-aovivo`); não precisa de outro projeto. (Para rodar a nuvem sozinha, use Base directory `cloud`.)
2. **Banco (Supabase):** crie um projeto no Supabase (de preferência um novo só para o Palco) e copie o endereço de conexão: **Connect > Transaction pooler** (porta 6543), trocando `[YOUR-PASSWORD]` pela senha do banco. Cole no Netlify como a variável `DATABASE_URL`. As tabelas (prefixo `palco_`, com RLS ligado) são criadas sozinhas na primeira chamada.
3. Gere as chaves da licença no seu computador: `node scripts/gerar-chave.mjs`. Ele imprime uma chave **pública** e uma **privada**.
4. Em **Project configuration > Environment variables** crie:
   - `LICENSE_PRIVATE_JWK` = a chave privada (marque como segredo; nunca no Git nem em conversa).
   - `APP_SECRET` = qualquer texto longo e aleatório.
   - `CORTESIA_EMAILS` = e-mails dos testadores, separados por vírgula (Palco Pro sem pagar).
   - `ADMIN_EMAILS` = o seu e-mail (administrador) e `ADMIN_KEY` = a sua senha de administrador (também lê o registro de avisos de pagamento).
   - `DOWNLOAD_URL_WINDOWS` e `DOWNLOAD_URL_MAC` = endereços dos instaladores.
   - `RESEND_API_KEY` e `EMAIL_FROM` = para o e-mail do código (veja abaixo).
   - Depois, para cobrar: `ASAAS_API_KEY`, `ASAAS_BASE_URL`, `ASAAS_WEBHOOK_TOKEN`.
5. No GitHub (Settings > Secrets and variables > Actions > **Variables**) crie `PALCO_NUVEM_URL` (o endereço do site no Netlify, sem barra no fim, ex.: `https://palco-aovivo.netlify.app`) e `PALCO_LICENCA_CHAVE` (a chave **pública**). Com as duas, o próximo instalador já exige login e licença; sem elas o app abre livre.

**E-mail do código:** o Resend só envia para qualquer pessoa depois de verificar um domínio seu. Sem domínio, só chega para o e-mail dono da conta do Resend.

Custos: o plano grátis do Netlify cobre a fase de testes.
