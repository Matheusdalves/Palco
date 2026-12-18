# Palco: guia para continuar o trabalho

App de playback ao vivo (VS/multitracks) do Matheus, em português. Motor C++17 + interface Dear ImGui/DX11 (Windows).
Resumo para o usuário (não técnico): `%USERPROFILE%\Documents\Palco\RESUMO-DO-PROJETO.md`.

## 1. Onde fica cada coisa
- **Repo (git):** `%USERPROFILE%\Documents\palco-engine`. `Downloads\palco-engine` é o pacote original: NUNCA gravar lá.
  - Use sempre caminhos ABSOLUTOS. `[IO.File]` no PowerShell resolve caminho relativo contra o Downloads.
- **Build** (MSVC 2022, /MT; o tester gera `/MAP` para achar endereços de falha):
  ```
  & "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build "%USERPROFILE%\Documents\palco-engine\build" --config Release --target palco_tester -- /m /v:m
  ```
  Alvos: `palco_tester` (o app), `palco_play`, `palco_import`, `palco_render`, `palco_tests`, `palco_import_tests`. Saída em `build\Release\`.
- **Testes:** `build\Release\palco_tests.exe` e `build\Release\palco_import_tests.exe`; os dois terminam com "TODOS OS TESTES PASSARAM".
  - `palco_tests` (motor): click, rotas, buses/grupos, fade, pulos/quantização, guia/redirect, loop, parar no fim, transpose alinhado, arranjos, click livre, música só de click (+ andamento ao vivo), contagem falada, estresse de rotas em outra thread, mapToDevice.
  - `palco_import_tests` (importação): nomes de stems, tom/BPM pelo nome, click, pasta → .palco, arranjos (ida e volta), WAV mapeado, prefetcher, seções pela guia/marcadores, biblioteca (varredura só-leitura, prepareVs), setlist portátil `lib:`, nomes estragados (mojibake/NFD), vozes da contagem falada.
- **Versões instaladas:** `%USERPROFILE%\Documents\Palco\Versões\vNN - AAAA-MM-DD\`.
  - Cada pasta tem os 4 exes, `palco_tester_config.txt` (config + setlist), `modelos\ggml-base-q5_1.bin` (modelo de voz do whisper) e `O QUE MUDOU.txt`.
  - `Versões\LEIA-ME.txt` lista as versões, mais nova em cima.
  - Atalhos "Palco (mais recente).lnk" em `Versões\` e na Área de Trabalho (`%USERPROFILE%\OneDrive\Área de Trabalho`).
  - **v38 (07/12/2026, versão atual; "Palco (mais recente)" aponta para ela; 1ª abertura sem `tema` no config mostra "Escolha o seu visual"):** modo Palco na tela Ao vivo (`drawStage*`, padrão) x Completo/Preparar (Tab); temas em `Theme.cpp` (struct `Tokens`, `setTheme`, config `tema`/`layout_ao_vivo`); popup Aparência.
  - **Atual: v35** (02/12/2026, visual estilo Apple + logo; tema em `tools/tester/Theme.h/.cpp`, ícone/logo em `tools/tester/res/palco.rc`). v34 = Edit VS/Medley. A v33 recebeu fix1 a fix12 (guia/click do VS no tom original com andamento: `cueStretch_`) no lugar; backups `palco_tester.exe.antes-fixN`. Na v34 o modelo de voz é hardlink do da v33.
- **Biblioteca de VS:** `%USERPROFILE%\Documents\Palco\VS` (padrão; o config tem a linha `library`). Uma subpasta por VS.
- **Falhas:** `<pasta Palco>\falhas` (a pasta acima de `Versões`): `.dmp`, `.txt` com o RVA e `ultima-falha.txt`. O Palco avisa na abertura seguinte.
  - Para mapear o RVA: `build\Release\palco_tester.map`.
  - O "Documents" do Windows dele é `OneDrive\Documentos`; NÃO use `SHGetKnownFolderPath` para a pasta do Palco.
- **Ganchos de ambiente** (capturas/testes; com PALCO_BIBLIOTECA o config nunca é gravado):
  - `PALCO_TELA=0..7`: tela inicial (7 Edit VS; 0 Ao vivo, 1 Setlist, 2 Pad, 3 Devices, 4 MIDI, 5 Ajuda, 6 Biblioteca).
  - `PALCO_CAPTURA="música|seção|seção do pulo[|arranjo|editor|secao|padkey]"`: toca em SILÊNCIO e agenda um pulo; nada de rascunho nem de pergunta ao fechar.
  - `PALCO_TEMA=premium|dourado|calmo|aurora|preto` e `PALCO_LAYOUT=palco|completo` (v38: só nesta execução).
  - `PALCO_ABRIR=seletor|click|soclick|catalogo|saidas|medley|aparencia`: abre uma das caixas ao iniciar (catalogo = "+" de Devices; saidas = "Saídas da …" da interface ativa). `PALCO_BIBLIOTECA=<pasta>`: outra biblioteca, só nesta execução.
  - Testes: `PALCO_TESTE_EDICAO`, `_RESPOSTA`, `_TROCA`, `_PASTA`, `_SAIDAS`, `_FALHA`, `_BIB`, `_SOCLICK` (ver `TesterApp.cpp`).
- **Scripts auxiliares** (ficam no scratchpad da sessão e podem sumir; refazer se preciso):
  - `shots.ps1 -Exe -Out [-Tela] [-Captura] [-Wait]`: fecha o Palco SÓ se não houver `edicao-nao-salva.txt`, abre com os ganchos, captura a janela (PrintWindow) e fecha.
  - `capture.ps1 -Out`: captura a janela do Palco aberto.
  - Sandboxes com hardlinks (`cmd /c mklink /H`) dos stems para testar sem tocar nas pastas dele.

## 2. Arquitetura
- **Engine** (`src/Engine.cpp`, `include/palco/Engine.h`):
  - A UI manda comandos por uma fila SPSC; o estado é publicado em atômicos.
  - Buses: Banda, Click, Guia, Pad e grupos (Bateria…Vozes); rotas por bus/canal/saída.
  - Stretcher (signalsmith) por destino para o transpose; o click e a guia nunca são transpostos.
  - Fade só nos buses de música.
  - Pulos com quantização; a guia anuncia o destino (redirect com pré-roll de 2 compassos e crossfade de 5 ms).
  - Arranjos (`Song::order`, evento ArrStep); a contagem vem sempre antes.
  - Click gerado (`renderClick`) e click livre (`setFreeClick`, no bus Click, fora do fade, para no Play).
  - `setSongTempo` muda o BPM ao vivo (música só de click).
  - `mapToDevice`: saídas que a placa não tem ficam MUDAS; nunca são misturadas nas que existem.
  - Qualquer parada volta a pos 0.
- **SongLoader/Import** (`src/SongLoader.cpp`, `src/Import.cpp`):
  - .palco em texto: title, bpm, beats, key, transpose, pad_key, offset, click off, section, arrangement/item/active_arrangement, stem.
  - `importFolder`: classifica stems pelo nome; tom/BPM pelo nome da pasta; BPM e início pelo click.
  - `detectSections`: marcadores do WAV ou falas da guia (whisper com prompt de nomes de seção); "Contagem" antes da Intro; repetições NÃO numeradas, a não ser que a guia fale o número.
  - `composeAccents` desfaz mojibake de zip (CP437/CP1252) e NFD → NFC.
  - Biblioteca: `scanVs`/`scanLibrary` (só leitura, WAV pelo cabeçalho), `prepareVs`, `defaultPalcoPath`.
  - Setlist portátil: `toSetlistPath`/`fromSetlistPath` (`lib:`).
  - `setImportCancel` (em Import.cpp) é conferido na guia, no whisper (`abort_callback`), na decodificação e antes de gravar.
- **Prefetcher:** lê adiantado os WAV mapeados da música atual.
- **Tester** (`tools/tester/TesterApp.cpp`):
  - Telas: Ao vivo (topo, setlist em cartões, timeline/onda com selos ou linha de compassos para "só click", mixer agrupado ou editor de arranjo), Setlist, Biblioteca, Pad, Saídas, MIDI, Ajuda.
  - `renderAudio` usa `cbOutputs_` (fixo por placa aberta), NUNCA `outputs_` da tela.
  - Setlist incremental: `Entry::slot`/`LoadJob::slot` dão a ordem; cada música entra no motor quando fica pronta; tocando, aplica ao parar.
  - O destrutor cancela as importações e espera no máximo 1,5 s; senão encerra o processo.
  - Rascunho de arranjo: `.palco.rascunho` + `edicao-nao-salva.txt` ao lado do config.
  - Janela de pasta numa thread STA, com véu sobre o Palco. `main_win32.cpp`: WM_CLOSE pergunta se houver edição não salva; filtro de falhas.

## 3. Estado atual (v33)
- **Arranjos:** editor com blocos (mover, duplicar, excluir, renomear, + Seção, desfazer/refazer, prévia). O Original é só leitura (mexer cria uma cópia). Fica salvo no .palco com backup. "Usar este arranjo". A faixa mostra a ordem do arranjo; "Ver original".
- **Biblioteca:** aba com pasta editável, tabela (nome, artista, tom, BPM, compasso, duração, stems, Pronto/Novo), busca, ordenação, "Só novos", Preparar / Preparar todos, "+ Setlist" e clique duplo para só ouvir ("fora da setlist"). O "Adicionar" da setlist abre essa lista e tem "Só click" e "Abrir pasta…".
- **Click livre:** bloco CLICK (toque liga/desliga). Segurar 0,5 s ou botão direito abre BPM digitável, ±1/±5, Tap, 2/4, 3/4, 4/4, 6/8 (acento no 1 e no 4), acento e "Usar BPM da música".
- **Só click:** música sem áudio no config (`click|compasso|compassos|contagem|nome`); "sem fim" = 9999 compassos. Excluir pede confirmação.
- **Saídas por grupo** (Igual à Banda por padrão); 2ª saída; proteção de canais.
- **Topo:** um botão único de Play (borda verde piscando ao tocar); parar volta ao início. Larguras fixas: o Play não anda. Blocos PAD, CLICK, Repetir, Parar no fim e Fade.
- **Tom (−/+):** transpose sem mudar o andamento. Caixa do tom do pad (segurar o PAD).
- **Onda com fundo por seção e selos:** tocando, só os selos agendam o pulo; clicar de novo cancela. Parado, clicar posiciona.
- **Perfis de interface (fix7):** `perfis\*.txt` ao lado do config (`src/InterfaceProfile.cpp`). Detecta pelo VID/PID do endpoint (registro MMDevices), aplica canais/modo/rotas; Saídas mostra "Porta N Esq/Dir"; assistentes "Para onde vai cada parte?" e "Criar perfil desta interface" (bip por canal); desconectar = aviso âmbar, sem trocar de saída. C-Media 7.1 USB (VID_0D8C&PID_0102, driver da Microsoft): Porta 1 = canais 2/1, Porta 2 = 8/7, Porta 3 = 4/3, Porta 4 = 6/5 (Esq/Dir).
- **Devices (fix8, antes "Saídas"):** sub-abas Interfaces (cartões 200×130 com desenho ou foto `imagem` do perfil, "⋯", "+", Avançado recolhido) | Endereçamento | Teste; faixa de avisos no topo. Fotos: WIC em `main_win32.cpp` (`setImageHooks`). "Remover da lista" renomeia o perfil para `.removido`.
- **Catálogo e caixa de saídas (fix9):** `perfis\catalogo.txt` (criado com `defaultCatalogText()` se faltar; 24 modelos, mapa 1..N em pares, só a C-Media verificada). "+" abre o catálogo (busca, conectadas primeiro, "Outro dispositivo…"). Clicar num cartão abre "Saídas da …" por saída física (`physicalOutputs`, `assignFromRoutes`/`routesFromAssign`; `sem_uso` no perfil). Até 64 saídas.
- **ASIO (Windows 64 bits):** `src/AsioHost.cpp` (interface COM própria, sem o SDK da Steinberg). Drivers lidos de `HKLM\SOFTWARE\ASIO` entram na lista de placas como "Nome (ASIO)" (chave `asio:{CLSID}`); `TesterApp::openAudio` usa `asio_` em vez do miniaudio (`asioActive_`), 48 kHz, buffer mais perto do escolhido, até 64 saídas. Pedido de reset do driver reabre quando parado. Só como principal (a 2ª interface continua WASAPI). Botão "Painel do driver ASIO" em Avançado.
- **Duas interfaces (fix10):** principal dá o relógio; motor com ch1+ch2 saídas; canais da secundária vão por `DeviceLink` (FIFO + Catmull-Rom + PI, `src/DeviceLink.cpp`), principal atrasada pela linha de atraso (`updateAlignment`; ponte ≥ p1 + buffer inteiro da 2ª). Config: `device2`, `device2key`, `device2ch`, `adjust`, `routes_dual`, `aviso_exclusivo`. Pergunta ao conectar (`drawLinkAsk`, só interfaces com perfil/catálogo). `PALCO_LOG_PONTE=<arquivo>` registra FIFO/razão a cada 1 s. Teste real (C-Media + USB Audio CODEC, buffer 20 ms): 0 faltas em 160 s, ponte 85 ms, principal +95 ms.
- **Bloco 1 (fix11):** setlists salvas em `<Palco>\Setlists\*.setlist` (config `setlist_nome`; a aberta é salva junto com o config; excluir = `.removido`); "Aprender" na aba MIDI (config `aprender <ação> <tecla N|nota N ch C|cc|pc>`; vínculo MIDI aprendido não dispara o mapa padrão); mix por música (linhas `mix <dB> <mudo> <solo> <stem>` no .palco); andamento `tempo_pct` (Song::setTempoPct escala bpm/offset/stems e corrige o tom no stretcher: pitchFix; a guia e o click do VS sobem de tom junto). Cópia `.palco.antes-fix11` na 1ª escrita.
- **Medley (v34):** `include/palco/Medley.h` (.medley: `trecho <tom> <and%> <junção> <xfade> <pausa> <seção>\t<lib:VS>\t<rótulo>`), `buildMedleySong` monta uma Song com `Stem::pieces`, `tempoMap` (beatAt/barAt/isDownbeat/clickAt) e `pitchMap` (tom e pad por trecho; `appliedPitch_` no motor). Guia: os 2 compassos antes de cada trecho de outra música tocam o aviso do VS do trecho. `openMedleyFile` (SongLoader) abre por `lib:`. Medleys em `<biblioteca>\Medleys`, aparecem na Biblioteca (artist "Medley"); `Entry::isMedley` não grava .palco. `palco_render x.medley out.wav --outputs N --lib <pasta>`.
- **Contagem falada:** opção na caixa do CLICK ("Falar 1, 2, 3, 4" + volume em dB; config `contagem_falada <0|1> <dB>`). O motor (`renderCount`, `Song::countAt`/`countNumber`) fala o número do tempo no bus Click em cada tempo da contagem: antes da 1ª seção, seções "Contagem…", posição negativa (contagem entre músicas) e trechos de medley com `TempoSeg::count` (compassos vazios com "Contagem falada", mesmo com a opção desligada). Vozes em `<dados>\contagem\1.wav..12.wav` (`loadCountVoice`, `include/palco/CountVoice.h`): gravadas na 1ª vez com a voz do computador (`platform::synthesizeCountVoice`: PowerShell + System.Speech no Windows, pt-BR se houver; `say` no Mac), nunca por cima de um 1.wav que já existe; a pessoa pode trocar pelas próprias gravações e clicar em Recarregar.
- **Resto:** .palco gravado na 1ª importação; setlist portátil e "indisponível"; relatório de falhas; rascunho e proteção ao fechar.

## 4. Regras do Matheus (NÃO violar)
- **Visual:**
  - Não copiar marca, visual ou cores da MultiTracks/Playback; só formas genéricas, com a identidade e a paleta do Palco.
  - Topo só com ícones e tooltips, alvos grandes. Posições fixas: o Play não muda de lugar.
  - Não mudar posições da tela sem pedido; ajuste visual é só acabamento.
  - Manter as cores das seções e a paleta do Palco.
- **Arquivos dele:**
  - Não instalar nada sem perguntar. Nada de YouTube.
  - Nunca modificar os arquivos originais dele; testar em cópias.
  - Backup `.palco.antes-*` antes de sobrescrever um .palco.
  - Nunca apagar arquivo dele sem o sim explícito (nem duplicata).
- **Fechar o Palco:** pode fechar e reabrir sem perguntar para aplicar mudanças pedidas, MAS nunca se existir `edicao-nao-salva.txt` na pasta da versão: nesse caso, avisar e esperar.
- **Comportamento do player:**
  - Seções: não numerar repetições automaticamente (só quando a guia fala o número). "Contagem" antes da Intro.
  - Pulo padrão: "Fim da seção".
  - Fade só na música (nunca click e guia): 4 s para sair, 6 s para entrar, num botão único.
  - Qualquer parada volta ao início. Botão único de Play, com a borda piscando ao tocar.
  - Tocando, clicar na onda não move; só os selos agendam; clicar de novo no selo agendado cancela.
- **Privacidade:** não expor dados pessoais dele (nome, e-mail, caminhos) a serviços externos.

## 5. Modo econômico (pedido em 01/12/2026)
- No máximo 1 captura por ajuste, e só quando a mudança for visual.
- Testes completos só em mudança de motor ou áudio; em ajuste visual, compilar e conferir uma vez.
- Atualizar a versão atual no lugar: backup `palco_tester.exe.antes-fixN`, uma nota curta no `O QUE MUDOU.txt`, reabrir pelo atalho da Área de Trabalho, commit em português. Pasta vNN nova só quando ele pedir.
- Respostas curtas para ele, sem relatório técnico longo. Juntar pedidos quando der.

## 6. Pendências conhecidas
- VB-Cable (CABLE In 16ch) abre com 2 canais: saídas 3–4 ficam mudas. Aviso âmbar no rodapé; ele pode ajustar os canais no painel do VB-Cable (já oferecemos o passo a passo).
- "Áudio mono" do Windows ligado quebra o estéreo dividido (aviso no rodapé; não mudar configurações do Windows por ele).
- Cópia duplicada do modelo em `Versões\v29 - 2026-11-26\modelos`: esperando o sim dele para apagar.
- 3 VS fora da biblioteca, em `Downloads\Telegram Desktop`: mover só com o sim dele.
- Ideia adiada: transformar áudio em VS (separação com Demucs, click e guia gerados). Só com o OK dele para instalar o modelo. Sem YouTube.

## 7. Distribuição (Windows e Mac, 08/12/2026)
- **Plataforma:** `tools/tester/Platform.h/.cpp` (diálogos, pasta de dados, recursos, fontes, NFC, falhas). `main_win32.cpp` (DX11, padrão no Windows) e `main_glfw.cpp` (GLFW 3.4 + OpenGL 3; Mac sempre, Windows com `-DPALCO_UI_GLFW=ON`).
- **Pasta de dados:** ao lado do .exe (Versões\ e build, como sempre); instalado (há `palco-instalado.txt` ao lado do .exe) = `%USERPROFILE%\Documents\Palco`; Mac = `~/Library/Application Support/Palco`; `PALCO_DADOS=<pasta>` força outra.
- **Fontes:** as do Windows; sem elas (Mac ou `PALCO_FONTES_EMBUTIDAS=1`) usa `resources/fonts` (Inter OFL + Material Icons Apache, com remapeamento dos códigos do Segoe em `Theme.cpp`).
- **Modelo do whisper:** `<dados>/modelos` e, se faltar, `<recursos>/modelos` (instalador e bundle).
- **Instalador:** `installer/palco.iss` (Inno Setup, per-user possível com /CURRENTUSER). Build de distribuição: `-DPALCO_DIST=ON` (GGML_NATIVE OFF, AVX2). Mac: bundle `Palco.app` (com.palco.app, ícone `resources/mac/Palco.icns`, Info.plist em `resources/mac`).
- **CI:** `.github/workflows/release.yml` (Windows + Mac universal por lipo). Release no repo privado Matheusdalves/Palco: sozinha quando a main chega com um `PALCO_VERSION` novo no CMakeLists.txt (ou por tag v*). Runners: windows-latest (sem -G, VS mais novo) e macos-15. Ver `INSTALAR.md`.
