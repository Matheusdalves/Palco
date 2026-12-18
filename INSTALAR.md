# Instalar o Palco

O instalador traz só o programa. As músicas (VS) e setlists ficam no seu computador e não vão junto.

## Windows

1. Abra `Palco-Setup-<versão>.exe`.
2. Se aparecer "O Windows protegeu o computador" (SmartScreen), clique em **Mais informações** e depois em **Executar assim mesmo**. Isso aparece porque o instalador ainda não tem assinatura digital paga.
3. Siga as telas. O Palco é instalado em `Arquivos de Programas\Palco` e ganha um atalho no Menu Iniciar (e, se você marcar, na Área de Trabalho).
4. Configurações, setlists e perfis ficam em `Documentos\Palco`. A biblioteca padrão de VS é `Documentos\Palco\VS` (dá para trocar na aba Biblioteca).

Para desinstalar: Configurações do Windows > Aplicativos > Palco > Desinstalar. Suas músicas e setlists em `Documentos\Palco` não são apagadas.

## Mac (macOS 11 ou mais novo)

1. Abra `Palco-<versão>.dmg` e arraste o **Palco** para a pasta **Aplicativos**.
2. Na primeira vez, o Mac avisa que não pode verificar o desenvolvedor (o app não é assinado pela Apple). Para liberar:
   - abra **Ajustes do Sistema > Privacidade e Segurança**, role até o aviso do Palco e clique em **Abrir Mesmo Assim**; ou
   - no Terminal, rode:
     ```
     xattr -dr com.apple.quarantine /Applications/Palco.app
     ```
3. Quando o Palco pedir acesso à pasta das músicas (Documentos, Mesa, Transferências ou um SSD), clique em **Permitir**. Se negar sem querer: Ajustes do Sistema > Privacidade e Segurança > Arquivos e Pastas > Palco.
4. Configurações, setlists e perfis ficam em `~/Library/Application Support/Palco`. A biblioteca padrão de VS é `Documentos/Palco/VS`.

## Gerar os instaladores (para quem mantém o código)

- **Windows:** build com `-DPALCO_DIST=ON` e depois o Inno Setup:
  ```
  cmake -S . -B build-dist -G "Visual Studio 17 2022" -A x64 -DPALCO_DIST=ON
  cmake --build build-dist --config Release --target palco_tester
  ISCC.exe /DAppVersion=38.0.0 /DSourceDir=..\build-dist\Release /DModelDir=<pasta com ggml-base-q5_1.bin> /DOutDir=..\dist installer\palco.iss
  ```
- **Mac e Windows no GitHub:** `.github/workflows/release.yml` gera os dois em cada push na `main` (como artifacts). Uma tag `v*` (ex. `v38.0.1`) cria também a Release com os arquivos.
- **Testar a interface do Mac no Windows:** `-DPALCO_UI_GLFW=ON` compila a versão GLFW + OpenGL; `PALCO_FONTES_EMBUTIDAS=1` usa as fontes do Mac (Inter e Material Icons) e `PALCO_DADOS=<pasta>` usa outra pasta de dados.

## Atualizar

O Palco avisa sozinho quando sai versão nova (aviso azul no rodapé; também em Ajuda > "Procurar atualizações"). **Atualizar agora** baixa o instalador da Release, fecha o Palco, atualiza e abre de novo (Windows) ou abre o .dmg (Mac). Músicas, setlists e configurações não mudam. Não consulta durante capturas/testes; `PALCO_SEM_ATUALIZACAO=1` desliga a consulta.
