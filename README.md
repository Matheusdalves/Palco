# Palco Engine (nome provisório)

Prova técnica do motor de áudio do app de playback ao vivo. É o núcleo em C++
que depois será usado pela interface (Flutter) em iOS, Android, macOS e Windows.

## O que já faz

- Mixer de stems (mono/estéreo) com volume e mute sem estalos (rampas).
- 4 barramentos: banda, click, guia e pad.
- Matriz de roteamento: qualquer barramento para qualquer saída física (até 64).
  - 4+ saídas: banda/pad em 1-2 (PA), click na 3, guia na 4.
  - 2 saídas com `--split`: click+guia no esquerdo (ponto), banda em mono no direito (PA).
- Click gerado pelo motor, com acento no tempo 1.
- Seções (Intro, Verso, Refrão...) e saltos quantizados: agora, próximo tempo,
  próximo compasso ou fim da seção. Loop da seção e "parar no fim da seção".
- Thread de áudio sem mutex, sem alocação e sem I/O (comandos por fila lock-free).
- Leitura de WAV, FLAC e MP3, com conversão de taxa de amostragem.
- Drivers via miniaudio: Core Audio (Mac/iOS), WASAPI (Windows), AAudio (Android), ALSA/Pulse (Linux).

- Setlist com transições entre músicas:
  - **parar**: para no fim e deixa a próxima preparada;
  - **automático**: emenda na próxima, com contagem de click no intervalo;
  - **crossfade**: começa a próxima antes do fim, com fade cruzado.
- Pad contínuo que segue o tom de cada música e não para entre elas.
- Controle por MIDI (pedaleiras, teclados): program change escolhe a música,
  notas pulam seções, CC de pedal toca/pausa. O mapa é configurável.

Ainda não tem: troca de tom/andamento, ASIO e interface gráfica.

## Programa de teste com janela (Windows)

`palco_tester.exe` é uma janela simples para testar tudo sem digitar comandos:
montar a setlist com pastas de VS, tocar, pular seções, ajustar volumes, escolher
a placa de som e as saídas, e testar a pedaleira MIDI. A aba "Ajuda" explica o
passo a passo. Fica em `build\Release\palco_tester.exe` depois de compilar.

## Compilar

Precisa de CMake 3.20+ e um compilador C++17 (Xcode no Mac, Visual Studio 2022 no Windows).

```bash
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Testar com a placa de som

```bash
# lista as saídas de áudio e quantos canais cada uma tem
./build/palco_play --list

# toca a música de demonstração numa interface de 4 saídas (índice 2 da lista)
./build/palco_play --demo --device 2 --outputs 4

# interface estéreo: click no fone (L), banda no PA (R)
./build/palco_play --demo --outputs 2 --split
```

No Windows os executáveis ficam em `build\Release\`.

Com `--demo` toca uma setlist de 3 músicas sintetizadas (em E, A e D), com
crossfade da 1ª para a 2ª e contagem automática da 2ª para a 3ª.

Comandos durante a execução: `p` tocar/pausar, `j 3` pular para a seção 3 no
próximo compasso, `jn 3` pular agora, `l` loop, `e` parar no fim da seção,
`n`/`b` próxima/anterior música, `g 2` ir para a música 2, `pad` liga o pad,
`m 1` mutar stem 1, `v 1 0.5` volume do click, `r 0 3 4` banda nas saídas 3 e 4,
`s` status, `q` sair.

## Setlist

Um arquivo `.setlist` lista as músicas e a transição de cada uma para a próxima
(veja `examples/culto.setlist`):

```
title Culto de domingo
song "VS/Luz da Manhã [E] 72bpm" crossfade 4
song "VS/Rio de Graça" auto 2
song "VS/Ao Teu Altar/Ao Teu Altar.palco" stop
```

`./build/palco_play examples/culto.setlist --outputs 4`

## MIDI

`palco_play --list` mostra também as entradas MIDI. Para usar a porta 0:
`./build/palco_play --demo --midi 0`

Mapa padrão: program change N vai para a música N+1; nota 36 (C1) toca/pausa;
37/38 próxima/anterior; 39 loop; 40 parar no fim da seção; 41 pad; notas 48 a 59
(C2 a B2) pulam para as seções 1 a 12 no próximo compasso; CC 64 (sustain)
toca/pausa. Para outro mapa: `--midi-map examples/pedaleira.midimap`.

## Usar seus VS (multitracks)

Coloque cada VS numa pasta, com um arquivo de áudio por instrumento (WAV, MP3
ou FLAC), como os pacotes costumam vir. Se veio em zip, é só extrair.

```
VS/
  Luz da Manhã [E] 72bpm/
    01 Click.wav
    02 Guia.wav
    Bateria.wav
    Baixo.wav
    Teclado.wav
    Vozes.wav
```

E toque a pasta direto:

```bash
./build/palco_play "VS/Luz da Manhã [E] 72bpm" --outputs 4
```

O Palco reconhece sozinho:

- **o papel de cada stem pelo nome do arquivo** (português, inglês ou espanhol):
  click, guia (guia, guide, cue, contagem), pad (pad, ambiente, drone) vão para
  o ponto/pad; bateria, baixo, guitarras, violão, teclas, vozes, cordas e metais
  vão para o PA;
- **o tom e o BPM pelo nome da pasta** (`[E]`, `Tom Ab`, `(F#m)`, `- Bb`, `72bpm`);
- **o BPM, o compasso e onde começa o tempo 1 pelo próprio stem de click**, quando
  o nome não diz;
- quando o VS já tem click, o motor não gera outro (só faz a contagem entre músicas).

Para conferir o que foi reconhecido e gravar um `.palco` na pasta (onde você pode
marcar as seções), use:

```bash
./build/palco_import "VS/Luz da Manhã [E] 72bpm"        # uma música
./build/palco_import --all VS                            # todas as pastas de uma vez
./build/palco_import "VS/Luz da Manhã [E] 72bpm" --dry  # só mostra, não grava
```

Se a pasta já tiver um `.palco`, ele é usado no lugar do reconhecimento automático.
As seções são criadas sozinhas, nesta ordem de preferência:

1. **Marcadores gravados nos WAV** (Reaper, Pro Tools, Logic e outros gravam o
   chunk `cue`). O nome do marcador vira o nome da seção: "Chorus 2" vira
   "Refrão 2", "Verse" vira "Verso", "Bridge" vira "Ponte".
2. **Falas da faixa de guia** ("Refrão", "Ponte", "1, 2, 3, 4"): cada aviso
   marca o início da seção no tempo 1 seguinte. Por enquanto o Palco acha onde
   estão as falas, mas ainda não entende as palavras, então os nomes ficam
   provisórios ("Intro", "Parte 1", "Parte 2"...) para você renomear.
3. Sem nada disso, a música inteira vira uma seção só.

Tudo pode ser ajustado no `.palco` (linhas `section "Nome" compasso_inicial compassos`).

## Memória: tocando direto do disco

Arquivos WAV não são mais carregados inteiros na memória. O Palco abre o
arquivo mapeado na memória do sistema e lê só o trecho que está tocando. Uma
linha de leitura antecipada puxa do disco os próximos 4 segundos da música
atual, o começo de cada seção e o começo da próxima música da setlist, para
saltos e transições não engasgarem. WAV em 44,1 kHz toca numa placa em 48 kHz
com conversão de taxa na hora. Outros formatos (MP3, FLAC) ainda são
decodificados inteiros na memória; para VS grandes, prefira WAV.

## Arquivo .palco

Também dá para escrever o `.palco` à mão, na mesma pasta dos stems:

```
title Minha Música
bpm 72
beats 4
key E
offset 0.25        # segundos de silêncio antes do tempo 1
click off          # o VS já tem click
section Intro 1 4
section Verso 5 8
section Refrão 13 8
stem "01 Click.wav" click
stem "02 Guia.wav" guide
stem Bateria.wav band
stem Baixo.wav band
stem Teclado.wav band
```

E rode `./build/palco_play "minha pasta/musica.palco" --outputs 4`.

## O que medir nesta prova técnica

1. Menor buffer estável (`--buffer 128`, `64`...) sem estalos em cada aparelho.
2. Se a interface multicanal abre com todos os canais em cada sistema.
3. Uso de CPU com 16 a 24 stems.

## Licenças de terceiros

miniaudio (domínio público / MIT-0), em `third_party/miniaudio`.
RtMidi 6.0.0 (licença tipo MIT), em `third_party/rtmidi`.
