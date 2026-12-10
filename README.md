# WiiGuitar Link

Use a guitarra do Guitar Hero do Wii no PC, pela rede, para jogar **Clone Hero** e **Fortnite Festival**.

```
Guitarra -> Wiimote -> Wii (homebrew) --Wi-Fi/UDP--> PC -> teclas ou guitarra de Xbox One virtual
```

Baixe o zip pronto na aba **[Releases](../../releases)**.

![Interface no Wii](docs/interface.png)

Na TV: status da conexão com o PC, os 4 Wiimotes com bateria, os trastes acendendo, as notas que você toca subindo
pela pista (com cauda nas notas longas), palheta, whammy e inclinação.

### Temas da tela (botão 2 no Wiimote)
Aperte só o **2** para trocar o visual (versão 1.2.0). A escolha fica salva em `settings.txt` na pasta do app.

| Clássico | Palco |
|---|---|
| ![Clássico](docs/interface.png) | ![Palco](docs/tema_palco.png) |
| **Painel** | **Sofá** |
| ![Painel](docs/tema_painel.png) | ![Sofá](docs/tema_sofa.png) |
| **Retrô** | **Canal** |
| ![Retrô](docs/tema_retro.png) | ![Canal](docs/tema_canal.png) |

- **Clássico**: o visual de sempre.
- **Palco**: pista em perspectiva, as notas somem no fundo; whammy e inclinação nas laterais.
- **Painel**: IP grande, os 4 Wiimotes com bateria e a qualidade do Wi-Fi nos últimos segundos (o PC manda as
  estatísticas enquanto o receptor está aberto).
- **Sofá**: letras grandes e alto contraste, para ler de longe.
- **Retrô**: neon de fliperama, placar de palhetadas e palhetadas por minuto.
- **Canal**: claro, no estilo dos menus de console dos anos 2000: cartões brancos, botões de vidro e barra cinza.

Desde a 1.2.1 o Painel e o Palco também mostram a **latência** Wii → PC → Wii, e o receptor mostra um resumo da
sessão ao fechar (tempo, palhetadas, perdas e latência). Com `--stats` o receptor mostra pacotes, perdas e latência numa linha que atualiza ao vivo.

A calibragem e a atualização sempre usam o visual clássico.

### Calibragem (1 + 2 no Wiimote)
Aperte **1 e 2 juntos** para abrir a calibragem: guitarra parada → levantada → whammy solto → whammy no fundo.
**Verde** (ou A) confirma, **vermelho** (ou B) volta. O Wii escolhe sozinho o eixo da inclinação, calcula o limite
do Star Power e passa a mandar o whammy já calibrado (0 a 100%). Fica salvo em `calib.txt` na pasta do app no SD.
Durante a calibragem a guitarra não manda nada para o jogo.

![Calibragem](docs/calibragem.png)

### Atualizar o Wii pela rede (sem tirar o cartão SD)
A partir da versão **1.1.1**, versões novas vão pela rede. Com o WiiGuitar Link aberto no Wii, na pasta `pc` do zip
novo:
```
python wiiguitar_receiver.py IP_DO_WII --update
```
A TV pergunta se quer instalar: **A** (ou verde) instala, **B** (ou vermelho) recusa. O Wii baixa o `boot.dol`,
confere o CRC e se é mesmo um app do Wii, grava `boot.new`, confere de novo no SD, guarda a versão atual em
`boot.bak` e só então troca. Depois volta ao Homebrew Channel; abra o app de novo. Se algo falhar, a versão antiga
continua no SD. Para instalar outro arquivo: `--update caminho/boot.dol`.
A primeira instalação da 1.1.1 ainda precisa ser pelo cartão SD.

![Atualização](docs/atualizacao.png)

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
Sem o IP, o receptor procura o Wii sozinho na rede (`python wiiguitar_receiver.py`). Se não achar, passe o IP.
Quando o PC conecta, os Wiimotes vibram rapidinho.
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
python wiiguitar_receiver.py IP --dry-run      # mostra as teclas que seriam apertadas (com o tempo em ms)
python wiiguitar_receiver.py IP --stats        # a cada 5 s: pacotes perdidos e palhetadas recuperadas
python wiiguitar_receiver.py IP --player auto  # usa o primeiro Wiimote com guitarra
python fake_wii.py --loss 0.3                  # simula o Wii perdendo 30% dos pacotes (IP 127.0.0.1)
```
Ao sair (Ctrl+C) o receptor mostra o resumo da conexão. Se aparecer muita perda, aproxime o Wii do roteador ou
troque o canal do Wi-Fi.

### Por que uma nota às vezes não saía (corrigido)
- **Wi-Fi perdendo pacotes**: se o pacote da palhetada se perdia, a nota sumia. Agora cada mudança vai 3 vezes,
  o estado é reenviado a cada 25 ms e o pacote leva um **contador de palhetadas**: se uma se perder, o PC percebe
  e toca a nota assim mesmo (com os trastes daquele momento).
- **Repique da palheta e trastes gastos**: um contato que "pisca" por 1-5 ms soltava a nota longa no meio do
  caminho ou contava duas palhetadas. O Wii agora filtra isso (traste só vale como solto depois de 10 ms; palheta
  com anti-repique).
- **Mau contato no conector da guitarra**: se a guitarra some por menos de 200 ms, o Wii mantém o estado.
- **Toques curtos demais**: uma tecla apertada e solta no mesmo quadro do jogo podia não ser vista. Agora toda
  tecla fica apertada pelo menos `min_hold_ms` (25) e entre soltar e apertar de novo passa `retap_gap_ms` (20).
- **Nota fantasma**: soltar e apertar o mesmo traste logo depois da palhetada gerava uma nota a mais.
- O timer do Windows passou a 1 ms (antes ~15 ms) e o mapper lê todos os pacotes da fila de uma vez.

Teclas, limites e perfis ficam em `pc/config.json` (`min_hold_ms`, `retap_gap_ms`, `strum_grace_ms`, `player`
pode ser `"auto"`, `wii_ip` vazio = procurar na rede). A inclinação usa `tilt_axis` (`pitch`/`roll`) e
`tilt_threshold`; descubra os valores com `--monitor`. No mapper, os ajustes ficam em `FestivalWii/wii_network.json`.

## Protocolo

Atualização: o PC oferece por UDP (`"WGUO"` + versão `char[16]` + tamanho u32 + CRC-32 u32); se aceitar, o Wii
conecta por **TCP na porta 4244**, manda `"WGUG"` e recebe o arquivo; no fim responde `"WGUK"` (instalado),
`"WGUN"` (recusado) ou `"WGUE"` + mensagem (erro) na porta 4243.

UDP. O PC manda `WGHI` para o Wii na porta **4242** a cada segundo (ou para a rede toda, se não souber o IP); o
Wii responde para o IP do PC na porta **4243** com pacotes de 20 bytes (big-endian): `"WGTR"`, versão (2), jogador,
botões (u16), whammy (u8), flags, pitch (s16), roll (s16), sequência por jogador (u32), contador de palhetadas
(u8), trastes da última palhetada (u8, bit7 = para cima). Cada mudança é enviada 3 vezes com a mesma sequência
(o PC ignora as cópias) e o estado é reenviado a cada 25 ms. O PC e o mapper também aceitam o pacote antigo
(versão 1, 18 bytes).
Estatísticas: enquanto recebe, o PC manda a cada meio segundo para a porta 4242 `"WGST"` + recebidos, perdidos,
palhetadas recuperadas e latência em ms (u32 cada; `0xFFFFFFFF` = ainda sem medida). O Wii 1.2.0 aceitava só os
16 primeiros bytes. Latência: o PC manda `"WGPI"` + token (u32) e o Wii devolve `"WGPO"` + o mesmo token na
porta 4243. O `WGST` também conta como sinal de vida do PC.
Flags: bit0 = guitarra conectada, bit1 = inclinada, bit2 = calibrado (com bit2, o PC usa o bit1 e o whammy como
vieram, sem os limites do `config.json`).

## Compilar

- **Wii**: devkitPro com devkitPPC/libogc. Na pasta `wii`: `make` (gera `boot.dol`).
  A interface (`wii/source/ui.c`) não depende do libogc; `wii/tools/preview.c` compila o mesmo código no PC (MSVC,
  `build_preview.bat`) e salva quadros da tela como imagem, para ajustar o visual sem o Wii.
- **Mapper**: .NET 8 SDK. Na pasta `fim`: `dotnet build -c Release -p:Platform=x64`. Copie `GipSyntheticEx.dll` e
  `PlasticBandToGip.dll` da [release Beta 4 do FestivalInstrumentMapper](https://github.com/InvoxiPlayGames/FestivalInstrumentMapper/releases).

## Testes

```
cd pc && python -m unittest discover -s tests -v     # receptor: teclas, palhetada, perdas, emotes, UDP de verdade
wii\tests\build_tests.bat                            # lógica do Wii (filtros, calibragem, pacote) compilada no PC
```
Os testes do receptor tocam centenas de notas aleatórias passando por uma rede simulada com 20-50% de perda,
pacotes duplicados e fora de ordem, e conferem que nenhuma nota some, nenhuma sobra e nenhuma tecla fica presa.
A lógica do Wii fica em `wii/source/logic.c` (sem libogc) justamente para poder ser testada no PC.

## Notas técnicas do Wii (IOS)

- O "não bloquear" do socket é `0x04` no IOS (o `O_NONBLOCK` do newlib é outro valor e trava o `recvfrom`).
- `net_poll` não serviu; o loop usa só `recvfrom` não-bloqueante.
- Endereços passados para `net_sendto` precisam de `sin_len = 8` e tamanho 8, senão dá `-22` (EINVAL).

## Licença

GPL-2.0 (mesma do FestivalInstrumentMapper, incluído em `fim/`). Créditos do mapper a InvoxiPlayGames,
TheNathannator e colaboradores.
