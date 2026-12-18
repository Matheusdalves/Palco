# Nuvem do Palco

Servidor dos planos da nuvem (20, 50 e 100 músicas) e do login do Palco Live.
Roda na Cloudflare: Workers (servidor), D1 (banco de dados) e R2 (os VS).
**Os preços em `src/plans.ts` são provisórios** até o Matheus aprovar.

## O que faz
- Login sem senha: código de 6 dígitos por e-mail (`/v1/auth/code`, `/v1/auth/verify`).
- **Licença do computador (tipo Waves):** `POST /v1/license` devolve uma licença assinada (Ed25519) presa a este computador, que vale 30 dias sem internet; o app confere a assinatura sozinho e renova quando tem rede. Cada computador ocupa uma das 3 vagas da conta; "Desativar este computador" (no app) ou "Meus dispositivos" (no site) libera a vaga.
- Planos e aparelhos: o celular/tablet (Palco Live) só abre com plano em dia e dentro do limite de aparelhos; o computador não conta.
- Envio dos VS pelo computador (`POST /v1/songs` devolve um link por arquivo; `.../complete` confere se tudo chegou).
- Download no celular/tablet antes do culto (`GET /v1/songs/<id>/download`), com links que vencem em 6 h.
- Cobrança pelo Asaas (Pix, boleto ou cartão): `POST /v1/checkout` cria a assinatura; o webhook libera o plano quando o pagamento cai.
- Excluir a conta pelo app (`DELETE /v1/me`), exigência da Apple.

## Testar no computador (sem conta em lugar nenhum)
```
cd cloud
npm install
npm run db:local
npx wrangler dev --port 8787     # em outro terminal
npm test                          # TODOS OS TESTES PASSARAM
```
O arquivo `.dev.vars` (não vai para o Git) precisa de `APP_SECRET=...` e `ASAAS_WEBHOOK_TOKEN=webhook-teste`.

## Licença do app: chaves e testadores
```
node scripts/gerar-chave.mjs     # imprime a chave PÚBLICA (hex) e a PRIVADA (JWK)
npx wrangler secret put LICENSE_PRIVATE_JWK     # cole a PRIVADA (nunca no Git)
npx wrangler secret put CORTESIA_EMAILS         # e-mails dos testadores, separados por vírgula: Palco Pro sem pagar
```
No GitHub (Settings > Secrets and variables > Actions > **Variables**) crie `PALCO_NUVEM_URL` (endereço do Worker) e `PALCO_LICENCA_CHAVE` (a PÚBLICA). Com as duas, o build do app passa a exigir login e licença; sem elas o app abre livre.
Teste local: coloque `LICENSE_PRIVATE_JWK=<jwk>` no `.dev.vars` e rode `PALCO_LICENCA_PUB=<hex> npm test`.

## Publicar (quando os preços estiverem aprovados)
Tudo abaixo é feito pelo Matheus, nas contas dele:
1. Conta na Cloudflare; `npx wrangler login`.
2. `npx wrangler d1 create palco` e colocar o id em `wrangler.toml`; `npx wrangler d1 execute palco --remote --file=schema.sql`.
3. `npx wrangler r2 bucket create palco-vs` e uma chave de API do R2 (S3).
4. Segredos: `npx wrangler secret put APP_SECRET`, `R2_ACCOUNT_ID`, `R2_BUCKET`, `R2_ACCESS_KEY_ID`, `R2_SECRET_ACCESS_KEY`, `RESEND_API_KEY`, `EMAIL_FROM`, `ASAAS_API_KEY`, `ASAAS_BASE_URL`, `ASAAS_WEBHOOK_TOKEN`.
5. Em `wrangler.toml`, trocar `ENVIRONMENT = "dev"` por `"producao"` (senão o código de login volta na resposta).
6. `npx wrangler deploy` e, no Asaas, apontar o webhook para `https://<servidor>/v1/webhooks/asaas` com o mesmo token.

Custos: R2 US$ 0,015 por GB/mês (US$ 0,0185 a partir de 2027) com download grátis; Workers pago US$ 5/mês.
