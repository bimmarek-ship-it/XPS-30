# XS-30 Sampler

Sampler VST3 + standalone, inspirado no conceito do XPS-30. Não é um produto Roland
e não contém sons da Roland.

## Gerar o programa para Windows (escolha um)

**A) No seu PC**
1. Instale o Visual Studio Community (marque "Desenvolvimento para desktop com C++"),
   o CMake e o Git.
2. Extraia o zip, abra o terminal na pasta XS30 e rode:
   `cmake -S . -B build -A x64`
   `cmake --build build --config Release`
3. O resultado fica em `build\XS30_artefacts\Release`.

**B) Pelo GitHub + AppVeyor (sem instalar nada)**
1. Crie um repositório no GitHub e envie o conteúdo da pasta XS30. O `appveyor.yml`
   precisa ficar na raiz do repositório.
2. Entre em ci.appveyor.com com a conta do GitHub, clique em New project e escolha o repositório.
3. Clique em New build e espere terminar.
4. Na aba Artifacts, baixe `XS30-Windows.zip`.

## Instalar
- VST3: copie a pasta `XS-30 Sampler.vst3` para `C:\Program Files\Common Files\VST3`.
- Standalone: abra o `.exe` e escolha seu teclado MIDI em Options > Audio/MIDI Settings.

## Timbres
Copie o conteúdo de `Timbres` para `Documentos\XS30 Timbres`.
Cada subpasta vira uma categoria (Piano, Pads, Strings, Metais...).
Aceita `.sfz` e `.wav` (um WAV solto é tocado com a nota original em C4).
Os dois timbres "Demo" são sintéticos e servem só para testar.

## Limites desta versão
- Não abre arquivos da Roland (.syx, bancos do XPS-30).
- SFZ básico: faixas de tecla e velocity, loop, volume, afinação e pan.
- Amostras são carregadas na memória (até cerca de 1 GB por timbre).
