# Apple EarPods Bridge (USB-C to Lightning Adapter on Windows)

[English](README.md) | **Português**

Ponte leve em user-mode (C++ / WinUSB + WASAPI) que faz o **Adaptador de USB-C para Lightning da Apple** (`USB\VID_05AC&PID_1710`, modelo **A2868** / **MUQX3AM/A**, **MUQX3ZM/A**, **MUQX3BE/A**) com **EarPods Lightning** funcionar normalmente no **Windows 10 e Windows 11** — corrigindo o **Erro Código 10 ("Este dispositivo não pode ser iniciado")** (`0xC000000E` / `0xC0440025` no `usbaudio2.sys`), mantendo o controle de volume pelo Windows, os botões físicos `+/-` e `Play/Pause` do cabo, painel dark nativo (PT/EN), sons de conexão/desconexão e inicialização com o Windows.

> **Download rápido (sem precisar compilar):** baixe o `AppleEarPodsBridge.exe` pronto em [Releases](https://github.com/ijustgotanidea/apple-earpods-windows/releases/latest) após fazer os Passos 1–3 abaixo (ou compile você mesmo no Passo 4).

---

## Por que não funciona nativamente no Windows (e funciona no macOS)

O adaptador expõe uma interface **USB Audio Class 2.0 (UAC2)** + **HID** padrão, mas esbarra em **3 bloqueios do Windows**:

1. **Falha de validação do BOS Descriptor (`bcdUSB = 0x0210`):** o `usbhub3.sys` solicita o descritor BOS e registra falha na validação (`DescriptorValidationInfo4` bit `0x02000000`).
2. **Falha de validação do Serial Number String Descriptor:** o `usbhub3.sys` rejeita o descritor de número de série (`Validation Failure of Serial Number String Descriptor`), tenta enumerar 4 vezes (`EnumerationRetryCount = 4`) e derruba o dispositivo composto (`usbccgp.sys`) com **Erro Código 10 (`0xC000000E` / `STATUS_NO_SUCH_DEVICE`)** antes mesmo de carregar o áudio.
3. **Falta de suporte a *Implicit Feedback* no `usbaudio2.sys`:** mesmo após destravar a enumeração USB, o driver nativo `usbaudio2.sys` da Microsoft recusa iniciar o áudio com **Erro Código 10 / `0xC0440025`** (Evento 37 no Log do Sistema):
   > `The driver could not find a feedback endpoint for an asynchronous data OUT endpoint`

   O adaptador usa saída isócrona assíncrona (`EP 0x01`, `bmAttributes = 0x05`, 16/24-bit estéreo) sincronizada por **Implicit Feedback** vindo da entrada do microfone (`EP 0x81`, `bmAttributes = 0x25`, 16/24-bit mono). macOS e Linux suportam *Implicit Feedback*; o `usbaudio2.sys` do Windows oficialmente não suporta.

### Como este projeto resolve

```text
Apps do Windows (YouTube, jogos, Discord...)
        │  (saída selecionada: "CABLE Input")
        ▼
   [ VB-Cable ]
        │  (WASAPI Capture em "CABLE Output" @ 48 kHz 16-bit estéreo)
        ▼
[ AppleEarPodsBridge.exe ] ──(WinUSB Isochronous OUT EP 0x01 + Implicit Feedback IN EP 0x81)──► Adaptador Apple → EarPods
```

A interface `MI_03` (HID) continua com o driver nativo `HidUsb`, mantendo os botões do cabo funcionando normalmente.

---

## Guia completo passo a passo (todos os comandos)

> **Pré-requisito de hardware:** conecte o **fone Lightning no adaptador** antes de plugar no PC (o adaptador só enumera no USB quando há um acessório Lightning conectado). Se sua placa-mãe não tiver USB-C, funciona em um hub USB com porta USB-C (testado em hub UGREEN).

### Passo 1 — Destravar a enumeração USB no Registro do Windows

Abra um **Prompt de Comando (CMD) ou PowerShell como Administrador** e execute os comandos abaixo para instruir o `usbhub3.sys` a ignorar as duas validações que bloqueiam o `05AC:1710`:

```cmd
reg add HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v SkipBOSDescriptorQuery /t REG_DWORD /d 1 /f
reg add HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v IgnoreHWSerNum /t REG_BINARY /d 01 /f
reg add HKLM\SYSTEM\CurrentControlSet\Control\usbflags /v IgnoreHWSerNum05AC1710 /t REG_BINARY /d 01 /f
```

> **Nota sobre a revisão do firmware (`2018`):** este adaptador reportou `REV_2018` (`USB\VID_05AC&PID_1710&REV_2018`). Se o seu tiver outra revisão (ex.: `REV_1116`), consulte o Hardware ID com o comando abaixo e substitua `2018` nos dois primeiros `reg add`:
> ```powershell
> Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match 'VID_05AC&PID_1710' } | ForEach-Object { (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_HardwareIds).Data }
> ```

Depois de rodar os comandos, **despluque e plugue novamente** o adaptador (com o fone conectado).
Neste ponto:
- `USB Composite Device` (`VID_05AC&PID_1710`) passa para status **`OK`**.
- `USB Input Device` / `HID-compliant consumer control device` (`MI_03`, botões do cabo) passam para **`OK`**.
- `USB-C to Lightning Adapter` (`MI_00`) aparece sob *Controladores de som, vídeo e jogos* com erro Código 10 (`0xC0440025`) no `usbaudio2.sys` (esperado antes do Passo 2).

---

### Passo 2 — Trocar o driver apenas da interface de áudio (`MI_00`) para WinUSB via Zadig

1. Baixe e execute o **[Zadig](https://zadig.akeo.ie/)**.
2. No menu **Options**, marque **List All Devices** *(mantenha **Ignore Hubs or Composite Parents** marcado)*.
3. Selecione **`USB-C to Lightning Adapter (Interface 0)`** e confirme:
   - **USB ID:** `05AC` `1710` `00`
   - **Driver atual:** `usbaudio2`
   - **Não altere** a `Interface 3` (ela controla os botões do cabo).
4. Selecione **`WinUSB`** no alvo à direita e clique em **Replace Driver**.

*(Opcional — teste direto de áudio antes do VB-Cable)*: compile o CLI (`.\build.ps1 -Cli`) e rode `.\AppleEarPodsBridgeCli.exe --tone-test` para tocar 3 notas suaves (2,5s) direto no fone e verificar o microfone.

---

### Passo 3 — Instalar o VB-Cable (e opcionalmente o Hi-Fi Cable para o Microfone)

1. Baixe o **VBCABLE Driver Pack** em **[vb-audio.com/Cable](https://vb-audio.com/Cable/)**.
2. Extraia o `.zip`, clique com o botão direito em **`VBCABLE_Setup_x64.exe`** → **Executar como administrador** → **Install Driver**.
3. *(Opcional — para usar o microfone do fone)* Baixe o **[VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/#DownloadASIOBridge)** (grátis, na mesma página) e rode o instalador `x64` como Administrador → **Install Driver**.
4. **Reinicie o Windows.**
5. Após reiniciar:
   - Nas opções de som do Windows (barra de tarefas), selecione **`CABLE Input (VB-Audio Virtual Cable)`** como dispositivo de **Saída**.
   - *(Se instalou o Hi-Fi Cable pro microfone)* Aperte `Win + R` → digite `mmsys.cpl` → aba **Gravação** → clique direito em **`Hi-Fi Cable Output`** → **Propriedades → Avançado** → mude para **`2 canais, 24 bits, 48000 Hz`** (precisa igualar os `48000 Hz` do `Hi-Fi Cable Input`, senão o Hi-Fi Cable fica mudo), e selecione **`Hi-Fi Cable Output`** como microfone no Windows / Discord / jogos.
   - *(Se NÃO usa o mic do fone)* Confira em Gravação se o seu microfone principal não foi trocado automaticamente para `CABLE Output`.

---

### Passo 4 — Compilar e executar o app ponte

Testado com **MinGW-w64 / WinLibs GCC** (`g++`, `windres`) no Windows 11.

```powershell
# Compilar o app principal com ícone na bandeja (AppleEarPodsBridge.exe)
.\build.ps1

# Compilar modo console (AppleEarPodsBridgeCli.exe) e rodar self-test
.\build.ps1 -Test

# Testar som direto no fone (3 notas em 48 kHz + leitura do microfone)
.\AppleEarPodsBridgeCli.exe --tone-test

# Rodar ponte em modo console por 5 segundos exibindo estatísticas
.\AppleEarPodsBridgeCli.exe --seconds 5
```

#### Flags de linha de comando
- `--minimized` — inicia oculto direto na bandeja (usado automaticamente no Startup do Windows).
- `--rename-devices` — renomeia `CABLE Input` → **`Apple EarPods`** e `Hi-Fi Cable Output` → **`Apple EarPods Mic`** no Som do Windows (também disponível no clique direito do ícone da bandeja).
- `--reset-names` — restaura os nomes padrão `CABLE Input` e `Hi-Fi Cable Output`.
- `--self-test` — testa o ring buffer SPSC, overflow/drain, `FbQueue`, clamping de volume e o resampler adaptativo com drift simulado de `+-100 ppm`.
- `--tone-test` — toca 3 notas suaves (2,5s) direto no fone e mede o pico do microfone (padrão `-15 dB`).
- `--console` — roda no terminal exibindo estatísticas a cada 2s (`pkts`, `errs`, `fill`, `underruns`).
- `--seconds <N>` — roda em modo console por `N` segundos e encerra.
- `--vol <dB>` — define o ganho de hardware da Feature Unit 2 em dB (padrão `0.0`, faixa `-76.0` a `0.0`).

#### Iniciar com o Windows (Startup)
Você pode ativar/desativar pelo checkbox **Iniciar com o Windows** no painel (clique esquerdo no ícone da bandeja) ou pelo menu de clique direito. Isso grava/remove automaticamente:
```cmd
reg add HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v AppleEarPodsBridge /t REG_SZ /d "\"C:\caminho\para\AppleEarPodsBridge.exe\" --minimized" /f
```

---

## Diagnóstico USB (comandos usados na investigação)

Caso precise depurar outro adaptador ou revisão de firmware, estes foram os comandos nativos do Windows usados para capturar o trace do `usbhub3.sys` e ler o erro do `usbaudio2.sys`:

```cmd
:: 1. Capturar trace de enumeração USB (executar como Administrador)
logman start usbtrace -p Microsoft-Windows-USB-USBHUB3 -o C:\Temp\usbtrace.etl -ets
:: (desplugue e plugue o adaptador, aguarde 3 segundos)
logman stop usbtrace -ets
```

```powershell
# 2. Ler eventos relevantes do trace capturado
Get-WinEvent -Path 'C:\Temp\usbtrace.etl' -Oldest | Where-Object { $_.TaskDisplayName -ne 'USB 3.0 Hub Driver Rundown' }

# 3. Conferir erros do usbaudio2 no Log do Sistema
Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='usbaudio2'} -MaxEvents 10 | Format-List
```

---

## Como desfazer todas as alterações

1. Feche o `AppleEarPodsBridge.exe` (clique direito no ícone da bandeja → **Sair**).
2. Remova as chaves de registro (Prompt/PowerShell como Administrador):
   ```cmd
   reg delete HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v SkipBOSDescriptorQuery /f
   reg delete HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v IgnoreHWSerNum /f
   reg delete HKLM\SYSTEM\CurrentControlSet\Control\usbflags /v IgnoreHWSerNum05AC1710 /f
   ```
3. No **Gerenciador de Dispositivos**, clique com o botão direito em `USB-C to Lightning Adapter` (sob *Dispositivos USB*) → **Desinstalar dispositivo** (marcando a opção de excluir o driver) e reconecte para voltar ao `usbaudio2` padrão.
4. Opcionalmente, desinstale o VB-Cable rodando `VBCABLE_Setup_x64.exe` como Administrador → **Remove Driver**.

---

## Arquivos do repositório

- `src/audio_sync.h` — ring buffer SPSC lock-free (`StereoRing`), resampler adaptativo (`AdaptivePuller`) e fila de *Implicit Feedback* (`FbQueue`), sem dependências de SO.
- `src/usb_audio.h` / `src/usb_audio.cpp` — carregamento dinâmico de `winusb.dll`, descoberta do `05AC:1710`, sessão RAII com drain seguro de IRPs no `CancelIoEx`, streaming isócrono OUT + IN e modo `--tone-test`.
- `src/wasapi_capture.h` / `src/wasapi_capture.cpp` — captura WASAPI em `CABLE Output` (48 kHz 16-bit estéreo via `AUTOCONVERTPCM`) com COM RAII.
- `src/ui.h` / `src/ui.cpp` — painel compacto Win32 (status ao vivo, slider de ganho DAC, checkbox de Startup em `HKCU\...\Run`), ícone na bandeja thread-safe e recuperação `TaskbarCreated`.
- `src/main.cpp` — entrada, wiring das threads, CLI e `--self-test`.
- `assets/app.rc`, `assets/earpods_on.ico`, `assets/earpods_wait.ico` — ícones (conectado / aguardando).
- `build.ps1` — script de build (tray e CLI/testes).
