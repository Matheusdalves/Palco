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

Ainda não tem: setlist com transições, troca de tom/andamento, MIDI, ASIO e interface gráfica.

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

Comandos durante a execução: `p` tocar/pausar, `j 3` pular para a seção 3 no
próximo compasso, `jn 3` pular agora, `l` loop, `e` parar no fim da seção,
`m 1` mutar stem 1, `v 1 0.5` volume do click, `r 0 3 4` banda nas saídas 3 e 4, `q` sair.

## Usar seus próprios stems

Crie um arquivo `.palco` na mesma pasta dos stems:

```
title Minha Música
bpm 72
beats 4
section Intro 1 4
section Verso 5 8
section Refrao 13 8
stem bateria.wav band
stem baixo.wav band
stem teclado.wav band
stem guia.wav guide
```

E rode `./build/palco_play minha-musica.palco --outputs 4`.

## O que medir nesta prova técnica

1. Menor buffer estável (`--buffer 128`, `64`...) sem estalos em cada aparelho.
2. Se a interface multicanal abre com todos os canais em cada sistema.
3. Uso de CPU com 16 a 24 stems.

## Licenças de terceiros

miniaudio (domínio público / MIT-0), em `third_party/miniaudio`.
