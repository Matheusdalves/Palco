# Nuvem do Palco

Servidor do login, da licença do computador, dos planos e dos aparelhos do Palco.
Roda no **Netlify** (Function + Netlify DB, que é Postgres) e sobe sozinho a cada push no GitHub.
**Os preços em `src/plans.ts` seguem os aprovados pelo Matheus em 16/12/2026.**

## O que faz
- Login sem senha: código de 6 dígitos por e-mail (`/v1/auth/code`, `/v1/auth/verify`).
- **Licença do computador (tipo Waves):** `POST /v1/license` devolve uma licença assinada (Ed25519) presa a este computador, que vale 30 dias sem internet; o app confere a assinatura sozinho e renova quando tem rede. Cada computador ocupa uma das 3 vagas da conta; "Desativar este computador" (no app) ou "Meus dispositivos" (no site) libera a vaga.
- Planos e aparelhos: celular, tablet e computador contam no limite; o site não conta.
- Envio dos VS (`POST /v1/songs`) e download no celular/tablet: precisam de um armazenamento S3 (variáveis `R2_*`). **Ainda não ligado no Netlify**; sem isso essas rotas não funcionam. Login e licença não dependem disso.
- Cobrança pelo Asaas (Pix, boleto ou cartão): `POST /v1/checkout` e o webhook `/v1/webhooks/asaas`.
- Excluir a conta pelo app (`DELETE /v1/me`), exigência da Apple.

## Testar no computador (sem conta em lugar nenhum)
```
cd cloud
npm install
npm test        # Postgres em memória (PGlite): TODOS OS TESTES PASSARAM
npm run typecheck
```

## Publicar no Netlify (uma vez)
1. **Projeto único:** o `netlify.toml` da raiz já publica o site (`site/`) e esta nuvem na mesma URL (projeto `palco-aovivo`); não precisa de outro projeto. (Para rodar a nuvem sozinha, use Base directory `cloud`.)
2. No projeto: **Extensions > Netlify DB > Install** (cria o banco Postgres e a variável `NETLIFY_DATABASE_URL` sozinho). As tabelas são criadas na primeira chamada.
3. Gere as chaves da licença no seu computador: `node scripts/gerar-chave.mjs`. Ele imprime uma chave **pública** e uma **privada**.
4. Em **Project configuration > Environment variables** crie:
   - `LICENSE_PRIVATE_JWK` = a chave privada (marque como segredo; nunca no Git nem em conversa).
   - `APP_SECRET` = qualquer texto longo e aleatório.
   - `CORTESIA_EMAILS` = e-mails dos testadores, separados por vírgula (Palco Pro sem pagar).
   - `ADMIN_KEY` = senha curta só sua, para ler o registro de avisos da Kiwify.
   - `RESEND_API_KEY` e `EMAIL_FROM` = para o e-mail do código (veja abaixo).
   - Depois, para cobrar: `ASAAS_API_KEY`, `ASAAS_BASE_URL`, `ASAAS_WEBHOOK_TOKEN`.
5. No GitHub (Settings > Secrets and variables > Actions > **Variables**) crie `PALCO_NUVEM_URL` (o endereço do site no Netlify, sem barra no fim, ex.: `https://palco-aovivo.netlify.app`) e `PALCO_LICENCA_CHAVE` (a chave **pública**). Com as duas, o próximo instalador já exige login e licença; sem elas o app abre livre.

**E-mail do código:** o Resend só envia para qualquer pessoa depois de verificar um domínio seu. Sem domínio, só chega para o e-mail dono da conta do Resend.

Custos: o plano grátis do Netlify cobre a fase de testes.
