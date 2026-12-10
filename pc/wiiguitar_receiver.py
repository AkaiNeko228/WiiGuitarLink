"""
WiiGuitar Link - lado do PC (Windows)

Recebe o estado da guitarra enviado pelo Wii (UDP) e aperta teclas do
teclado, para jogar Clone Hero ou Fortnite Festival.

Uso:
    python wiiguitar_receiver.py                               (acha o Wii sozinho na rede)
    python wiiguitar_receiver.py 192.168.0.50                  (perfil clonehero)
    python wiiguitar_receiver.py 192.168.0.50 -p fortnite
    python wiiguitar_receiver.py 192.168.0.50 --monitor        (so mostra, nao aperta teclas)
    python wiiguitar_receiver.py 192.168.0.50 --stats          (pacotes, perdas e latencia ao vivo)
    python wiiguitar_receiver.py 192.168.0.50 --update         (instala o boot.dol novo no Wii pela rede)

Sem dependencias: so Python 3 do Windows.
"""
import argparse
import ctypes
import json
import os
import socket
import struct
import sys
import time
import zlib

WII_PORT = 4242
PC_PORT = 4243
HELLO_INTERVAL = 0.5      # s entre "WGHI" (e o ping) para o Wii
RELEASE_TIMEOUT = 0.5     # s sem pacotes -> solta todas as teclas
MAX_RECOVER = 4           # palhetadas perdidas recuperadas de uma vez (mais que isso = ressincroniza)
STATS_INTERVAL = 0.1      # s entre atualizacoes da linha ao vivo do --stats
UPD_PORT = 4244           # TCP: o Wii conecta aqui para baixar a atualizacao

BUTTON_BITS = [
    "green", "red", "yellow", "blue", "orange",
    "strum_up", "strum_down", "plus", "minus",
    "joy_up", "joy_down", "joy_left", "joy_right",
    "wm_a", "wm_b", "wm_1",
]
FRETS = ["green", "red", "yellow", "blue", "orange"]
HEADER = struct.Struct(">4sBBHBBhhI")       # v1: 18 bytes
STRUM_EXT = struct.Struct(">BB")             # v2: + contador de palhetadas, trastes da palhetada
PACKET_V1 = HEADER.size
PACKET_V2 = HEADER.size + STRUM_EXT.size

VK = {
    "enter": 0x0D, "escape": 0x1B, "esc": 0x1B, "space": 0x20, "tab": 0x09,
    "backspace": 0x08, "shift": 0x10, "ctrl": 0x11, "alt": 0x12,
    "lshift": 0xA0, "rshift": 0xA1, "lctrl": 0xA2, "rctrl": 0xA3,
    "left": 0x25, "up": 0x26, "right": 0x27, "down": 0x28,
    "insert": 0x2D, "delete": 0x2E, "home": 0x24, "end": 0x23,
    "pageup": 0x21, "pagedown": 0x22,
    ";": 0xBA, "=": 0xBB, ",": 0xBC, "-": 0xBD, ".": 0xBE, "/": 0xBF,
    "[": 0xDB, "\\": 0xDC, "]": 0xDD, "'": 0xDE,
}
for c in "abcdefghijklmnopqrstuvwxyz":
    VK[c] = ord(c.upper())
for d in "0123456789":
    VK[d] = ord(d)
for i in range(1, 13):
    VK[f"f{i}"] = 0x6F + i
for i in range(10):
    VK[f"num{i}"] = 0x60 + i
EXTENDED = {"left", "up", "right", "down", "insert", "delete", "home", "end",
            "pageup", "pagedown", "rctrl"}


# ----------------------------------------------------------------------------
# Envio de teclas (SendInput com scancode: funciona em jogos DirectInput/RawInput)
# ----------------------------------------------------------------------------
class WinInput:
    """Saida real: SendInput do Windows."""

    def __init__(self):
        from ctypes import wintypes
        self.user32 = ctypes.WinDLL("user32", use_last_error=True)
        ULONG_PTR = ctypes.c_size_t

        class KEYBDINPUT(ctypes.Structure):
            _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD),
                        ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                        ("dwExtraInfo", ULONG_PTR)]

        class MOUSEINPUT(ctypes.Structure):
            _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG),
                        ("mouseData", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
                        ("time", wintypes.DWORD), ("dwExtraInfo", ULONG_PTR)]

        class _U(ctypes.Union):
            _fields_ = [("ki", KEYBDINPUT), ("mi", MOUSEINPUT)]

        class INPUT(ctypes.Structure):
            _anonymous_ = ("u",)
            _fields_ = [("type", wintypes.DWORD), ("u", _U)]

        self.KEYBDINPUT, self.MOUSEINPUT, self.INPUT = KEYBDINPUT, MOUSEINPUT, INPUT
        self.user32.SendInput.argtypes = (wintypes.UINT, ctypes.POINTER(INPUT), ctypes.c_int)
        self.user32.MapVirtualKeyW.argtypes = (wintypes.UINT, wintypes.UINT)

    def key(self, name, down):
        scan = self.user32.MapVirtualKeyW(VK[name], 0)
        flags = 0x0008 | (0 if down else 0x0002)       # SCANCODE | KEYUP
        if name in EXTENDED:
            flags |= 0x0001
        inp = self.INPUT(type=1, ki=self.KEYBDINPUT(0, scan, flags, 0, 0))
        if self.user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(self.INPUT)) != 1:
            print(f"  aviso: o Windows recusou a tecla '{name}' (jogo rodando como administrador?)")

    def mouse(self, dx, dy):
        inp = self.INPUT(type=0, mi=self.MOUSEINPUT(int(dx), int(dy), 0, 0x0001, 0, 0))
        self.user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(self.INPUT))


class PrintOutput:
    """--dry-run: so mostra."""

    def __init__(self):
        self.t0 = time.monotonic()

    def key(self, name, down):
        print(f"  [{(time.monotonic() - self.t0) * 1000:8.1f} ms] {name} {'aperta' if down else 'solta'}")

    def mouse(self, dx, dy):
        print(f"  [{(time.monotonic() - self.t0) * 1000:8.1f} ms] mouse {dx:+d} {dy:+d}")


class Keyboard:
    """Fila de teclas com tempos minimos, para o jogo nunca perder um toque:
    - uma tecla fica apertada pelo menos `min_hold` (toque rapido demais some
      entre dois quadros do jogo);
    - entre soltar e apertar de novo a mesma tecla passa pelo menos `retap_gap`.
    Pedidos que chegam antes disso ficam na fila e saem no tick()."""

    def __init__(self, out, min_hold=0.025, retap_gap=0.020):
        self.out = out
        self.min_hold = min_hold
        self.gap = retap_gap
        self.down = {}       # tecla -> apertada desde
        self.up_since = {}   # tecla -> solta desde
        self.queue = {}      # tecla -> [True/False, ...] estados pedidos

    def is_down(self, name):
        return name in self.down

    def wants_down(self, name):
        q = self.queue.get(name)
        return q[-1] if q else name in self.down

    def press(self, name, now):
        self._want(name, True, now)

    def release(self, name, now):
        self._want(name, False, now)

    def retap(self, name, now):
        """Palhetada com o traste ja segurado: solta e aperta de novo."""
        if not name:
            return
        if self.wants_down(name):
            self._append(name, False)
        self._append(name, True)
        self._pump(name, now)

    def tap(self, name, now):
        self.retap(name, now)
        self._append(name, False)
        self._pump(name, now)

    def _append(self, name, want):
        q = self.queue.setdefault(name, [])
        cur = q[-1] if q else name in self.down
        if cur != want:
            q.append(want)

    def _want(self, name, want, now):
        if not name:
            return
        self._append(name, want)
        self._pump(name, now)

    def _pump(self, name, now):
        q = self.queue.get(name)
        while q:
            want = q[0]
            if want == (name in self.down):
                q.pop(0)
                continue
            if want:
                if now - self.up_since.get(name, -1e9) < self.gap - 1e-9:
                    break
                self.out.key(name, True)
                self.down[name] = now
            else:
                if now - self.down[name] < self.min_hold - 1e-9:
                    break
                self.out.key(name, False)
                del self.down[name]
                self.up_since[name] = now
            q.pop(0)

    def tick(self, now):
        for name in [n for n, q in self.queue.items() if q]:
            self._pump(name, now)

    def busy(self):
        return any(self.queue.values())

    def release_all(self, now):
        self.queue.clear()
        for name in list(self.down):
            self.out.key(name, False)
            del self.down[name]
            self.up_since[name] = now

    def mouse_move(self, dx, dy):
        if dx or dy:
            self.out.mouse(dx, dy)


class EmoteWheel:
    """Joystick da guitarra -> roda de emotes do Fortnite.
    Inclinou o joystick: segura a tecla de emote (B) e, depois que a roda abre,
    move o mouse na direcao do joystick. Soltou: solta a tecla (usa o emote).
    Mesmo um toque rapido no joystick espera a roda abrir e o mouse chegar."""

    SETTLE = 0.030   # s com o mouse parado antes de soltar a tecla

    def __init__(self, kb, cfg):
        self.kb = kb
        self.key = cfg.get("key", "b")
        self.dist = cfg.get("mouse_distance", 300)
        self.delay = cfg.get("open_delay_ms", 80) / 1000.0
        self.open = False
        self.closing = False
        self.opened_at = 0.0
        self.moved_at = 0.0
        self.target = (0, 0)
        self.moved = (0, 0)

    def update(self, active, now):
        dx = (1 if active.get("joy_right") else 0) - (1 if active.get("joy_left") else 0)
        dy = (1 if active.get("joy_down") else 0) - (1 if active.get("joy_up") else 0)
        if dx or dy:
            n = (dx * dx + dy * dy) ** 0.5
            self.target = (round(dx / n * self.dist), round(dy / n * self.dist))
            self.closing = False
            if not self.open:
                self.kb.press(self.key, now)
                self.open = True
                self.opened_at = now
                self.moved = (0, 0)
        elif self.open:
            self.closing = True
        self.tick(now)

    def tick(self, now):
        if not self.open:
            return
        if now - self.opened_at >= self.delay - 1e-9 and self.target != self.moved:
            mx, my = self.target[0] - self.moved[0], self.target[1] - self.moved[1]
            self.kb.mouse_move(mx, my)
            self.moved = self.target
            self.moved_at = now
        if self.closing and self.moved == self.target and self.moved != (0, 0) \
                and now - self.moved_at >= self.SETTLE - 1e-9:
            self.kb.release(self.key, now)
            self.open = self.closing = False

    def busy(self):
        return self.open

    def reset(self, now):
        if self.open:
            self.kb.release(self.key, now)
        self.open = self.closing = False


# ----------------------------------------------------------------------------
# Tradutores: estado da guitarra -> teclas
# ----------------------------------------------------------------------------
class Mapper:
    """Modo "direct" (Clone Hero): cada botao segurado = tecla segurada."""

    def __init__(self, kb, keys, emote=None):
        self.kb = kb
        self.keys = keys
        self.emote = emote
        self.active = {}
        self.prev = {}

    def key(self, action):
        return self.keys.get(action) or ""

    def set_action(self, action, on, now):
        k = self.key(action)
        if not k:
            return
        if on:
            self.kb.press(k, now)
        elif not self._shared_active(k):
            self.kb.release(k, now)

    def _shared_active(self, k):
        # mesma tecla em 2 acoes (ex: minus e tilt = espaco): so solta se nenhuma estiver ativa
        return any(self.key(a) == k and on for a, on in self.active.items())

    def update(self, active, now, strums=0, strum_info=0):
        """strums = palhetadas novas desde o ultimo pacote (inclui as que se perderam);
        strum_info = trastes na palhetada (bits 0-4), bit7 = para cima."""
        self.active = active
        for action, on in active.items():
            self.set_action(action, on, now)
        # palhetada cujo pacote se perdeu: toca a palheta rapidinho
        held = active.get("strum_up") or active.get("strum_down")
        if strums > 0 and not held:
            k = self.key("strum_up" if strum_info & 0x80 else "strum_down")
            if k:
                self.kb.tap(k, now)
        if self.emote:
            self.emote.update(active, now)
        self.prev = dict(active)

    def tick(self, now):
        if self.emote:
            self.emote.tick(now)
        self.kb.tick(now)

    def reset(self, now):
        if self.emote:
            self.emote.reset(now)
        self.kb.release_all(now)
        self.active = {}
        self.prev = {}


class StrumMapper(Mapper):
    """Modo "strum" (Fortnite Festival no teclado): os trastes so viram tecla
    quando voce palheta. A tecla fica segurada enquanto o traste estiver
    segurado (para notas longas)."""

    def __init__(self, kb, keys, grace_ms, emote=None):
        super().__init__(kb, keys, emote)
        self.grace = grace_ms / 1000.0
        self.last_strum = -1e9
        self.armed = set()   # trastes "valendo" desde a ultima palhetada
        self.hit = set()     # trastes ja tocados por essa palhetada (nao repete no "acorde atrasado")

    def update(self, active, now, strums=0, strum_info=0):
        self.active = active
        if strums > 0:
            self.last_strum = now
            self.hit = {f for i, f in enumerate(FRETS) if active.get(f) or strum_info & (1 << i)}
            for f in FRETS:
                k = self.key(f)
                if k and f in self.hit:
                    self.kb.retap(k, now)
                    self.armed.add(f)

        for f in FRETS:
            k = self.key(f)
            if not k:
                continue
            if active.get(f) and not self.prev.get(f) and f not in self.armed \
                    and f not in self.hit and now - self.last_strum <= self.grace:
                self.kb.press(k, now)    # acorde apertado um pouquinho depois da palhetada
                self.armed.add(f)
                self.hit.add(f)
            if not active.get(f) and f in self.armed:
                self.armed.discard(f)
                self.kb.release(k, now)

        for action, on in active.items():
            if action not in FRETS:
                self.set_action(action, on, now)
        if self.emote:
            self.emote.update(active, now)
        self.prev = dict(active)

    def reset(self, now):
        super().reset(now)
        self.armed.clear()
        self.hit.clear()


class Pinger:
    """Mede a ida e volta PC -> Wii -> PC: manda 'WGPI' + token, o Wii devolve 'WGPO' + token."""

    KEEP = 8

    def __init__(self):
        self.token = 0
        self.sent = {}
        self.rtt = None       # media suavizada, ms
        self.last = None
        self.best = None
        self.worst = None

    def make(self, now):
        self.token = (self.token + 1) & 0xFFFFFFFF
        self.sent[self.token] = now
        while len(self.sent) > self.KEEP:
            del self.sent[min(self.sent, key=self.sent.get)]
        return b"WGPI" + struct.pack(">I", self.token)

    def reply(self, data, now):
        """Trata um 'WGPO'; retorna a latencia em ms, ou None se nao for resposta valida."""
        if len(data) != 8 or data[:4] != b"WGPO":
            return None
        t = self.sent.pop(struct.unpack(">I", data[4:])[0], None)
        if t is None:
            return None
        ms = (now - t) * 1000.0
        self.last = ms
        self.rtt = ms if self.rtt is None else self.rtt * 0.7 + ms * 0.3
        self.best = ms if self.best is None else min(self.best, ms)
        self.worst = ms if self.worst is None else max(self.worst, ms)
        return ms

    def summary(self):
        if self.rtt is None:
            return "latencia: sem resposta do Wii (app do Wii antes da 1.2.1?)"
        return f"latencia: {self.rtt:.0f} ms (melhor {self.best:.0f}, pior {self.worst:.0f})"


def session_summary(seconds, strums, link, pinger, drops=()):
    m, s = divmod(int(seconds), 60)
    rate = strums * 60.0 / seconds if seconds > 0 else 0.0
    text = (f"Sessao: {m} min {s:02d} s, {strums} palhetadas ({rate:.0f} por minuto)\n"
            f"  {link.summary()}\n  {pinger.summary()}")
    if drops:
        text += (f"\n  quedas do Wi-Fi: {len(drops)} (maior {max(drops):.1f} s, "
                 f"total {sum(drops):.1f} s)")
    return text


# ----------------------------------------------------------------------------
# Pacotes
# ----------------------------------------------------------------------------
class Packet:
    __slots__ = ("version", "player", "buttons", "whammy", "flags", "pitch", "roll",
                 "seq", "strum_count", "strum_info")


def parse(data):
    """bytes -> Packet, ou None se nao for um pacote valido."""
    if len(data) not in (PACKET_V1, PACKET_V2) or data[:4] != b"WGTR":
        return None
    p = Packet()
    _, p.version, p.player, p.buttons, p.whammy, p.flags, p.pitch, p.roll, p.seq = HEADER.unpack_from(data)
    if p.version >= 2 and len(data) >= PACKET_V2:
        p.strum_count, p.strum_info = STRUM_EXT.unpack_from(data, HEADER.size)
    else:
        p.strum_count, p.strum_info = None, 0
    return p


def actions(p, cfg):
    active = {name: bool(p.buttons & (1 << i)) for i, name in enumerate(BUTTON_BITS)}
    if p.flags & 4:
        # o Wii foi calibrado (1 + 2 no Wiimote): ele mesmo diz se esta inclinada
        active["tilt"] = bool(p.flags & 2)
    else:
        tilt_val = p.pitch if cfg.get("tilt_axis", "pitch") == "pitch" else p.roll
        th = cfg.get("tilt_threshold", 45)
        active["tilt"] = tilt_val >= th if th >= 0 else tilt_val <= th
    active["whammy"] = p.whammy >= cfg.get("whammy_threshold", 60)
    return active


def newer(seq, last):
    return last is None or (((seq - last) & 0xFFFFFFFF) < 0x80000000 and seq != last)


class Link:
    """Acompanha os pacotes de um jogador: descarta repetidos/atrasados, conta
    perdas e calcula quantas palhetadas aconteceram (inclusive perdidas)."""

    def __init__(self):
        self.reset()
        self.received = self.lost = self.dupes = self.recovered = 0

    def reset(self):
        self.last_seq = None
        self.count = None
        self.prev_strum = False

    def accept(self, p):
        """Retorna o numero de palhetadas novas, ou None se o pacote deve ser ignorado."""
        if not newer(p.seq, self.last_seq):
            self.dupes += 1
            return None
        if self.last_seq is not None:
            self.lost += ((p.seq - self.last_seq) & 0xFFFFFFFF) - 1
        self.last_seq = p.seq
        self.received += 1

        strum = bool(p.buttons & ((1 << 5) | (1 << 6)))
        edge = strum and not self.prev_strum
        self.prev_strum = strum
        if p.strum_count is None:          # Wii antigo (v1): so a borda
            return 1 if edge else 0
        if self.count is None:
            n = 1 if edge else 0
        else:
            n = (p.strum_count - self.count) & 0xFF
            if n > MAX_RECOVER:            # pulo grande (Wii reiniciou?): ressincroniza
                n = 1 if edge else 0
        self.count = p.strum_count
        if n > (1 if edge else 0):
            self.recovered += n - (1 if edge else 0)
        return n

    def stats_packet(self, rtt_ms=None):
        """'WGST' + recebidos, perdidos, recuperados e latencia em ms (u32 big-endian):
        o Wii mostra a qualidade da rede. Sem latencia medida vai 0xFFFFFFFF."""
        m = 0xFFFFFFFF
        rtt = m if rtt_ms is None else min(int(round(rtt_ms)), 9999)
        return b"WGST" + struct.pack(">IIII", self.received & m, self.lost & m, self.recovered & m, rtt)

    def live(self, rtt_ms=None, drops=0):
        """Linha curta para o --stats ao vivo."""
        total = self.received + self.lost
        pct = 100.0 * self.lost / total if total else 0.0
        rtt = "--" if rtt_ms is None else f"{rtt_ms:.0f}"
        return (f"pacotes {self.received}  perdidos {self.lost} ({pct:.1f}%)  "
                f"recuperadas {self.recovered}  latencia {rtt} ms  quedas {drops}")

    def summary(self):
        total = self.received + self.lost
        pct = 100.0 * self.lost / total if total else 0.0
        return (f"pacotes: {self.received} recebidos, {self.lost} perdidos ({pct:.1f}%), "
                f"{self.dupes} copias ignoradas, {self.recovered} palhetadas recuperadas")


# ----------------------------------------------------------------------------
# Atualizacao do app do Wii pela rede
#   PC -> Wii (UDP 4242): "WGUO" + versao char[16] + tamanho u32 + crc32 u32
#   Wii -> PC (TCP 4244): "WGUG", e recebe o arquivo
#   Wii -> PC (UDP 4243): "WGUK" instalado, "WGUN" recusado, "WGUE" + mensagem
# ----------------------------------------------------------------------------
def make_offer(version, data):
    v = version.encode("ascii", "replace")[:15].ljust(16, b"\0")
    return b"WGUO" + v + struct.pack(">II", len(data), zlib.crc32(data))


def dol_looks_valid(data):
    """Mesma conferencia do Wii: cabecalho DOL com enderecos de memoria do Wii."""
    if len(data) < 0x100:
        return False

    def be32(o):
        return struct.unpack_from(">I", data, o)[0]

    def in_ram(a):
        return 0x80000000 <= a < 0x81800000

    if not in_ram(be32(0xE0)):
        return False
    has_text = False
    for i in range(18):
        off, addr, size = be32(i * 4), be32(0x48 + i * 4), be32(0x90 + i * 4)
        if not size:
            continue
        if off < 0x100 or off > len(data) or size > len(data) - off or not in_ram(addr):
            return False
        has_text = has_text or i < 7
    return has_text


def default_dol(here):
    for rel in (("..", "SD", "apps", "wiiguitarlink", "boot.dol"), ("..", "wii", "boot.dol")):
        path = os.path.normpath(os.path.join(here, *rel))
        if os.path.exists(path):
            return path
    return os.path.normpath(os.path.join(here, "..", "SD", "apps", "wiiguitarlink", "boot.dol"))


def dol_version(path):
    """Versao do meta.xml ao lado do boot.dol (ou '?')."""
    import re
    try:
        with open(os.path.join(os.path.dirname(path), "meta.xml"), encoding="utf-8") as f:
            m = re.search(r"<version>\s*([^<]+?)\s*</version>", f.read())
            return m.group(1) if m else "?"
    except OSError:
        return "?"


def run_update(sock, wii, data, version, tcp_port=UPD_PORT, timeout=180.0, log=print):
    """Oferece o boot.dol ao Wii e serve o arquivo quando ele aceitar.
    Retorna 0 instalado, 1 erro no Wii, 2 recusado na TV, 3 tempo esgotado."""
    tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        tcp.bind(("0.0.0.0", tcp_port))
    except OSError:
        log(f"A porta {tcp_port} (TCP) ja esta em uso.")
        return 1
    tcp.listen(1)
    tcp.settimeout(0.05)
    offer = make_offer(version, data)
    log(f"Oferecendo a versao {version} ({len(data) // 1024} KB) ao Wii. "
        "Abra o WiiGuitar Link e aperte A (ou verde) na TV para instalar.")
    start = time.monotonic()
    last = -1e9
    sent = False
    try:
        while time.monotonic() - start < timeout:
            now = time.monotonic()
            if now - last >= 1.0:
                try:
                    sock.sendto(b"WGHI", wii)
                    sock.sendto(offer, wii)
                except OSError as e:
                    log(f"Erro ao enviar para o Wii: {e}")
                last = now
            try:
                conn, addr = tcp.accept()
            except (socket.timeout, BlockingIOError):
                conn = None
            if conn:
                with conn:
                    conn.settimeout(15)
                    try:
                        hdr = b""
                        while len(hdr) < 4:
                            chunk = conn.recv(4 - len(hdr))
                            if not chunk:
                                break
                            hdr += chunk
                        if hdr == b"WGUG":
                            log(f"O Wii aceitou. Enviando {len(data)} bytes...")
                            conn.sendall(data)
                            sent = True
                            log("Enviado. O Wii esta conferindo e gravando no SD...")
                    except OSError as e:
                        log(f"A conexao com o Wii caiu: {e}")
            try:
                msg, addr = sock.recvfrom(64)
            except (socket.timeout, BlockingIOError, ConnectionResetError):
                continue
            if wii[0] == "255.255.255.255" and msg[:4] in (b"WGTR", b"WGUK", b"WGUN", b"WGUE"):
                wii = (addr[0], wii[1])
                log(f"Wii encontrado em {addr[0]}")
            if msg[:4] == b"WGUK":
                log("Atualizado! O Wii volta ao Homebrew Channel; abra o WiiGuitar Link de novo.")
                return 0
            if msg[:4] == b"WGUN":
                log("Atualizacao recusada na TV.")
                return 2
            if msg[:4] == b"WGUE":
                log("O Wii nao instalou: " + msg[4:].decode("ascii", "replace") +
                    ". A versao antiga continua no SD.")
                return 1
        log("Tempo esgotado: " + ("o Wii nao confirmou a gravacao." if sent else
                                  "ninguem aceitou na TV (o app do Wii esta aberto? e a versao 1.1.1 ou mais nova?)"))
        return 3
    finally:
        tcp.close()


# ----------------------------------------------------------------------------
def load_config(path):
    with open(path, encoding="utf-8") as f:
        cfg = json.load(f)
    for prof in cfg["profiles"].values():
        for action, k in prof["keys"].items():
            if k and k not in VK:
                sys.exit(f"Tecla desconhecida em config.json: '{k}' (acao '{action}')")
        ek = prof.get("emote_wheel", {}).get("key") if prof.get("emote_wheel") else None
        if ek and ek not in VK:
            sys.exit(f"Tecla de emote desconhecida em config.json: '{ek}'")
    return cfg


def make_mapper(prof, cfg, out):
    kb = Keyboard(out, cfg.get("min_hold_ms", 25) / 1000.0, cfg.get("retap_gap_ms", 20) / 1000.0)
    emote = EmoteWheel(kb, prof["emote_wheel"]) if prof.get("emote_wheel") else None
    if prof.get("mode") == "strum":
        return StrumMapper(kb, prof["keys"], cfg.get("strum_grace_ms", 40), emote)
    return Mapper(kb, prof["keys"], emote)


def parse_player(v):
    if v in (None, "", "auto", 0, "0"):
        return None
    n = int(v)
    if not 1 <= n <= 4:
        raise ValueError("jogador deve ser 1-4 ou auto")
    return n - 1


def high_res_timer(on):
    try:
        winmm = ctypes.WinDLL("winmm")
        (winmm.timeBeginPeriod if on else winmm.timeEndPeriod)(1)
    except (OSError, AttributeError):
        pass


def keep_responsive():
    """Evita que o Windows congele ou desacelere o receptor no meio do jogo:
    - QuickEdit: clicar na janela do console a deixa em modo de selecao, e o
      programa trava na proxima linha que escrever (as teclas param ate
      apertar Esc). Desligado aqui.
    - Economia de energia (EcoQoS) do Windows 11: com o jogo em foco, o
      receptor vira "processo de fundo" e passa a rodar devagar.
    - Prioridade alta: sao poucos ms de CPU, mas nunca podem atrasar."""
    if os.name != "nt":
        return
    try:
        from ctypes import wintypes
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.GetStdHandle.restype = wintypes.HANDLE
        k32.GetCurrentProcess.restype = wintypes.HANDLE
        k32.GetConsoleMode.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
        k32.SetConsoleMode.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        k32.SetPriorityClass.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        k32.SetProcessInformation.argtypes = (wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)

        stdin = k32.GetStdHandle(-10)
        mode = wintypes.DWORD()
        if k32.GetConsoleMode(stdin, ctypes.byref(mode)):
            ENABLE_QUICK_EDIT, ENABLE_EXTENDED_FLAGS = 0x0040, 0x0080
            k32.SetConsoleMode(stdin, (mode.value & ~ENABLE_QUICK_EDIT) | ENABLE_EXTENDED_FLAGS)

        class PowerThrottling(ctypes.Structure):
            _fields_ = [("Version", wintypes.ULONG), ("ControlMask", wintypes.ULONG),
                        ("StateMask", wintypes.ULONG)]
        # EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION controlados, ambos desligados
        pt = PowerThrottling(1, 0x1 | 0x4, 0)
        ProcessPowerThrottling = 4
        k32.SetProcessInformation(k32.GetCurrentProcess(), ProcessPowerThrottling,
                                  ctypes.byref(pt), ctypes.sizeof(pt))

        HIGH_PRIORITY_CLASS = 0x0080
        k32.SetPriorityClass(k32.GetCurrentProcess(), HIGH_PRIORITY_CLASS)
    except (OSError, AttributeError):
        pass


def main(argv=None):
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description="WiiGuitar Link - receptor do PC")
    ap.add_argument("wii_ip", nargs="?", help="IP mostrado na tela do Wii (vazio = procura na rede)")
    ap.add_argument("-p", "--profile", default="clonehero", help="clonehero ou fortnite")
    ap.add_argument("-c", "--config", default=os.path.join(here, "config.json"))
    ap.add_argument("--player", help="qual Wiimote usar (1-4 ou auto)")
    ap.add_argument("--monitor", action="store_true", help="so mostra os valores, sem apertar teclas")
    ap.add_argument("--dry-run", action="store_true", help="mostra as teclas em vez de aperta-las")
    ap.add_argument("--stats", action="store_true", help="mostra pacotes, perdas e latencia ao vivo")
    ap.add_argument("--port", type=int, default=PC_PORT, help=argparse.SUPPRESS)
    ap.add_argument("--wii-port", type=int, default=WII_PORT, help=argparse.SUPPRESS)
    ap.add_argument("--update", nargs="?", const="", metavar="BOOT.DOL",
                    help="instala o app do Wii pela rede (padrao: SD/apps/wiiguitarlink/boot.dol)")
    ap.add_argument("--upd-port", type=int, default=UPD_PORT, help=argparse.SUPPRESS)
    ap.add_argument("--duration", type=float, help=argparse.SUPPRESS)   # testes: sai sozinho
    args = ap.parse_args(argv)

    cfg = load_config(args.config)
    if args.profile not in cfg["profiles"]:
        sys.exit(f"Perfil '{args.profile}' nao existe. Opcoes: {', '.join(cfg['profiles'])}")
    prof = cfg["profiles"][args.profile]
    try:
        player = parse_player(args.player if args.player is not None else cfg.get("player", 1))
    except ValueError as e:
        sys.exit(str(e))

    wii_ip = (args.wii_ip or cfg.get("wii_ip") or "").strip().split(":")[0]   # aceita "IP:4242"
    discover = wii_ip in ("", "auto")

    out = PrintOutput() if args.dry_run else WinInput()
    mapper = make_mapper(prof, cfg, out)
    link = Link()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.bind(("0.0.0.0", args.port))   # o Wii envia para a porta 4243
    except OSError:
        sys.exit(f"A porta {args.port} ja esta em uso. Feche o FestivalInstrumentMapper "
                 "ou outro receptor aberto e tente de novo.")
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 16)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.settimeout(0.001)
    wii = ("255.255.255.255" if discover else wii_ip, args.wii_port)

    if args.update is not None:
        path = args.update or default_dol(here)
        try:
            with open(path, "rb") as f:
                data = f.read()
        except OSError:
            sys.exit(f"Nao achei o arquivo {path}")
        if not dol_looks_valid(data):
            sys.exit(f"{path} nao parece um boot.dol do Wii.")
        rc = run_update(sock, wii, data, dol_version(path), args.upd_port,
                        args.duration if args.duration else 180.0)
        sock.close()
        sys.exit(rc)

    high_res_timer(True)
    keep_responsive()

    who = "procurando o Wii na rede..." if discover else f"Wii {wii_ip}:{args.wii_port}"
    print(f"WiiGuitar Link -> {who} | perfil '{args.profile}' | "
          f"jogador {'auto' if player is None else player + 1}")
    if args.monitor:
        print("Modo monitor: nenhuma tecla sera apertada.")
    print("Ctrl+C para sair.\n")

    live = [False]            # a linha ao vivo do --stats esta na tela?

    def say(*a, **k):
        if live[0]:
            sys.stdout.write("\n")
            live[0] = False
        print(*a, **k)

    last_hello = -1e9
    pinger = Pinger()
    drops = []                # duracao de cada queda, s
    lost_at = None
    strums_total = 0
    connected_time = 0.0
    last_packet = None
    connected = False
    last_monitor = ""
    last_stats = time.monotonic()
    start = time.monotonic()

    try:
        while args.duration is None or time.monotonic() - start < args.duration:
            now = time.monotonic()
            if now - last_hello >= HELLO_INTERVAL:
                try:
                    sock.sendto(b"WGHI", wii)
                    if connected:
                        sock.sendto(pinger.make(now), wii)
                        sock.sendto(link.stats_packet(pinger.rtt), wii)
                except OSError as e:
                    say(f"Erro ao enviar para o Wii: {e}")
                last_hello = now

            try:
                data, addr = sock.recvfrom(64)
            except (socket.timeout, BlockingIOError, ConnectionResetError):
                data = None

            now = time.monotonic()
            if data and data[:4] == b"WGPO":
                pinger.reply(data, now)
                data = None
            p = parse(data) if data else None
            if p and player is None and p.flags & 1:
                player = p.player
                say(f"Usando o jogador {player + 1} (primeiro Wiimote com guitarra).")
            if p and p.player == player:
                if discover:
                    wii = (addr[0], args.wii_port)
                    discover = False
                    say(f"Wii encontrado em {addr[0]}")
                strums = link.accept(p)
                if strums is not None:
                    if last_packet is not None and connected:
                        connected_time += now - last_packet
                    strums_total += strums
                    last_packet = now
                    if not connected:
                        say("Conectado ao Wii!" + ("" if p.flags & 1 else " (guitarra nao detectada no Wiimote)"))
                        if lost_at is not None:
                            gap = now - lost_at
                            drops.append(gap)
                            say(f"  (ficou {gap:.1f} s sem sinal; queda {len(drops)} nesta sessao)")
                            lost_at = None
                        if p.version < 2:
                            say("  (app do Wii antigo: atualize o boot.dol para recuperar palhetadas perdidas)")
                        connected = True
                    active = actions(p, cfg)
                    if args.monitor:
                        on = " ".join(a for a, v in active.items() if v)
                        line = f"pitch={p.pitch:4d} roll={p.roll:4d} whammy={p.whammy:3d} | {on}"
                        if line != last_monitor:
                            say(line)
                            last_monitor = line
                    else:
                        mapper.update(active, now, strums, p.strum_info)

            if not args.monitor:
                mapper.tick(now)

            if connected and last_packet and now - last_packet > RELEASE_TIMEOUT:
                mapper.reset(now)
                say(f"Sem sinal do Wii... (teclas soltas) [{time.strftime('%H:%M:%S')}]")
                lost_at = last_packet
                connected = False
                link.reset()

            if args.stats and now - last_stats >= STATS_INTERVAL:
                sys.stdout.write("\r  " + link.live(pinger.rtt, len(drops)) + "    ")
                sys.stdout.flush()
                live[0] = True
                last_stats = now
    except KeyboardInterrupt:
        pass
    finally:
        mapper.reset(time.monotonic())
        if link.received:
            say("\n" + session_summary(connected_time, strums_total, link, pinger, drops))
        high_res_timer(False)
        sock.close()
        if not link.received:
            say("\n" + link.summary())
        say("Saindo.")


if __name__ == "__main__":
    main()
