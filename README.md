# WiiGuitar Link

Use a guitarra do Guitar Hero do Wii no PC, pela rede, para jogar **Clone Hero** e **Fortnite Festival**.

```
Guitarra -> Wiimote -> Wii (homebrew) --Wi-Fi/UDP--> PC -> teclas ou guitarra de Xbox One virtual
```

Baixe o zip pronto na aba **[Releases](../../releases)**.

![Interface no Wii](docs/interface.png)

Na TV: status da conexão com o PC, os 4 Wiimotes com bateria, os trastes acendendo, as notas que você toca subindo
pela pista (com cauda nas notas longas), palheta, whammy e inclinação.

### Calibragem (1 + 2 no Wiimote)
Aperte **1 e 2 juntos** para abrir a calibragem: guitarra parada → levantada → whammy solto → whammy no fundo.
**Verde** (ou A) confirma, **vermelho** (ou B) volta. O Wii escolhe sozinho o eixo da inclinação, calcula o limite
do Star Power e passa a mandar o whammy já calibrado (0 a 100%). Fica salvo em `calib.txt` na pasta do app no SD.
Durante a calibragem a guitarra não manda nada para o jogo.

![Calibragem](docs/calibragem.png)

## Conteúdo

| Pasta | O que é |
|---|---|
| `wii/` | Homebrew do Wii (C, libogc). Lê a guitarra e envia pela rede. |
| `pc/` | Receptor do Windows em Python (sem dependências). Transforma a guitarra em teclas. |
| `fim/` | Fork do [FestivalInstrumentMapper](https://github.com/InvoxiPlayGames/FestivalInstrumentMapper) com uma fonte nova, "Guitarra do Wii pela rede" (`fim/Devices/WiiNetworkDevice.cs`). Cria uma guitarra de Xbox One virtual para os modos Pro do Fortnite. |

No zip da Release: `SD/` (vai para o cartão SD), `pc/` e `FestivalWii/` (o mapper compilado).

## Instalação

1. **Wii**: precisa do Homebrew Channel e estar na mesma rede do PC (Wi-Fi 2,4 GHz, WPA2/WPA/WEP).
   Copie a pasta `SD/apps` do zip para a raiz do cartão SD.
2. Abra **WiiGuitar Link** no Homebrew Channel. A TV mostra o **IP do Wii** e os botões da guitarra.
3. **PC**: Python 3 instalado. Libere o Python no Firewall do Windows (rede Particular) se ele perguntar.

## Jogar

### Clone Hero (teclado)
Na pasta `pc`:
```
python wiiguitar_receiver.py IP_DO_WII
```
No Clone Hero, em **Settings > Controls**, adicione um teclado e configure cada botão apertando na guitarra.

| Guitarra | Tecla |
|---|---|
| Verde / Vermelho / Amarelo / Azul / Laranja | A / S / J / K / L |
| Palheta cima / baixo | ↑ / ↓ |
| + / − ou inclinar | Enter / Espaço |
| Whammy | W |

### Fortnite Festival no teclado (modos normais)
```
python wiiguitar_receiver.py IP_DO_WII -p fortnite
```
No teclado o Fortnite não tem palheta, então o programa só aperta a tecla do traste (**D F J K L**) **quando você
palheta**; notas longas: segure o traste. **−** ou inclinar = Overdrive (Espaço), **+** = Esc.

**Emotes:** inclinar o joystick da guitarra segura o **B** (roda de emotes) e move o mouse naquela direção (8
direções); soltar o joystick solta o B e usa o emote. Ajuste em `config.json` → `emote_wheel` (`key`,
`mouse_distance`, `open_delay_ms`).
O Fortnite precisa estar em foco.

### Fortnite Festival como guitarra (modos Pro) — experimental
1. Ative o **Modo de Desenvolvedor** do Windows (Configurações > Sistema > Para desenvolvedores).
2. Rode `FestivalWii/FestivalInstrumentMapper.exe` (pede administrador), escolha **Guitarra do Wii pela rede**,
   **Start Mapping** e digite o IP do Wii. Depois abra o Fortnite e escolha Pro Lead / Pro Bass.
3. Para desconectar: **+ e −** juntos.

> **Aviso:** em versões recentes do Windows 11 (26H2) com o **Microsoft GameInput 4.x**, o Fortnite não enxerga
> guitarras emuladas — nem as físicas mapeadas pelo FestivalInstrumentMapper original
> ([issue #166](https://github.com/InvoxiPlayGames/FestivalInstrumentMapper/issues/166)). Relatos dizem que trocar o
> GameInput pela versão 3.2.134 resolve; ainda não confirmamos isso com a guitarra do Wii. Use o modo teclado nesses casos.
>
> Não use o mapper e o receptor Python ao mesmo tempo (os dois escutam na porta 4243).

## Ferramentas

```
python wiiguitar_receiver.py IP --monitor      # mostra pitch/roll/whammy/botões, sem apertar nada
python wiiguitar_receiver.py IP --dry-run      # mostra as teclas que seriam apertadas
python fake_wii.py                             # simula o Wii (teste com IP 127.0.0.1)
```

Teclas, limites e perfis ficam em `pc/config.json`. A inclinação usa `tilt_axis` (`pitch`/`roll`) e
`tilt_threshold`; descubra os valores com `--monitor`. No mapper, os ajustes ficam em `FestivalWii/wii_network.json`.

## Protocolo

UDP. O PC manda `WGHI` para o Wii na porta **4242** a cada segundo; o Wii responde para o IP do PC na porta
**4243** com pacotes de 18 bytes (big-endian): `"WGTR"`, versão, jogador, botões (u16), whammy (u8), flags,
pitch (s16), roll (s16), sequência (u32). Enviados quando algo muda e a cada 50 ms.
Flags: bit0 = guitarra conectada, bit1 = inclinada, bit2 = calibrado (com bit2, o PC usa o bit1 e o whammy como
vieram, sem os limites do `config.json`).

## Compilar

- **Wii**: devkitPro com devkitPPC/libogc. Na pasta `wii`: `make` (gera `boot.dol`).
  A interface (`wii/source/ui.c`) não depende do libogc; `wii/tools/preview.c` compila o mesmo código no PC (MSVC,
  `build_preview.bat`) e salva quadros da tela como imagem, para ajustar o visual sem o Wii.
- **Mapper**: .NET 8 SDK. Na pasta `fim`: `dotnet build -c Release -p:Platform=x64`. Copie `GipSyntheticEx.dll` e
  `PlasticBandToGip.dll` da [release Beta 4 do FestivalInstrumentMapper](https://github.com/InvoxiPlayGames/FestivalInstrumentMapper/releases).

## Notas técnicas do Wii (IOS)

- O "não bloquear" do socket é `0x04` no IOS (o `O_NONBLOCK` do newlib é outro valor e trava o `recvfrom`).
- `net_poll` não serviu; o loop usa só `recvfrom` não-bloqueante.
- Endereços passados para `net_sendto` precisam de `sin_len = 8` e tamanho 8, senão dá `-22` (EINVAL).

## Licença

GPL-2.0 (mesma do FestivalInstrumentMapper, incluído em `fim/`). Créditos do mapper a InvoxiPlayGames,
TheNathannator e colaboradores.
