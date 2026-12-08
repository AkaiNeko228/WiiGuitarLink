"""
WiiGuitar Link - lado do PC (Windows)

Recebe o estado da guitarra enviado pelo Wii (UDP) e aperta teclas do
teclado, para jogar Clone Hero ou Fortnite Festival.

Uso:
    python wiiguitar_receiver.py 192.168.0.50                  (perfil clonehero)
    python wiiguitar_receiver.py 192.168.0.50 -p fortnite
    python wiiguitar_receiver.py 192.168.0.50 --monitor        (so mostra, nao aperta teclas)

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
from ctypes import wintypes

PORT = 4242
HELLO_INTERVAL = 1.0      # s entre "WGHI" para o Wii
RELEASE_TIMEOUT = 0.5     # s sem pacotes -> solta todas as teclas
RETAP_GAP = 0.012         # s entre soltar e apertar de novo a mesma tecla

BUTTON_BITS = [
    "green", "red", "yellow", "blue", "orange",
    "strum_up", "strum_down", "plus", "minus",
    "joy_up", "joy_down", "joy_left", "joy_right",
    "wm_a", "wm_b", "wm_1",
]
FRETS = ["green", "red", "yellow", "blue", "orange"]
PACKET = struct.Struct(">4sBBHBBhhI")

# ----------------------------------------------------------------------------
# Envio de teclas (SendInput com scancode: funciona em jogos DirectInput/RawInput)
# ----------------------------------------------------------------------------
user32 = ctypes.WinDLL("user32", use_last_error=True)

INPUT_KEYBOARD = 1
KEYEVENTF_EXTENDEDKEY = 0x0001
KEYEVENTF_KEYUP = 0x0002
KEYEVENTF_SCANCODE = 0x0008
MAPVK_VK_TO_VSC = 0
ULONG_PTR = ctypes.c_size_t


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD),
                ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                ("dwExtraInfo", ULONG_PTR)]


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG),
                ("mouseData", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
                ("time", wintypes.DWORD), ("dwExtraInfo", ULONG_PTR)]


INPUT_MOUSE = 0
MOUSEEVENTF_MOVE = 0x0001


class _INPUTUNION(ctypes.Union):
    _fields_ = [("ki", KEYBDINPUT), ("mi", MOUSEINPUT)]


class INPUT(ctypes.Structure):
    _anonymous_ = ("u",)
    _fields_ = [("type", wintypes.DWORD), ("u", _INPUTUNION)]


user32.SendInput.argtypes = (wintypes.UINT, ctypes.POINTER(INPUT), ctypes.c_int)
user32.MapVirtualKeyW.argtypes = (wintypes.UINT, wintypes.UINT)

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


class Keyboard:
    def __init__(self, dry_run=False):
        self.dry_run = dry_run
        self.down = set()

    def _send(self, name, up):
        if self.dry_run:
            print(f"  [tecla] {name} {'solta' if up else 'aperta'}")
            return
        vk = VK[name]
        scan = user32.MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)
        flags = KEYEVENTF_SCANCODE | (KEYEVENTF_KEYUP if up else 0)
        if name in EXTENDED:
            flags |= KEYEVENTF_EXTENDEDKEY
        inp = INPUT(type=INPUT_KEYBOARD, ki=KEYBDINPUT(0, scan, flags, 0, 0))
        user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(INPUT))

    def press(self, name):
        if name and name not in self.down:
            self._send(name, False)
            self.down.add(name)

    def release(self, name):
        if name and name in self.down:
            self._send(name, True)
            self.down.discard(name)

    def release_all(self):
        for name in list(self.down):
            self.release(name)

    def mouse_move(self, dx, dy):
        if not dx and not dy:
            return
        if self.dry_run:
            print(f"  [mouse] move {dx:+d} {dy:+d}")
            return
        inp = INPUT(type=INPUT_MOUSE, mi=MOUSEINPUT(int(dx), int(dy), 0, MOUSEEVENTF_MOVE, 0, 0))
        user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(INPUT))


class EmoteWheel:
    """Joystick da guitarra -> roda de emotes do Fortnite.
    Inclinou o joystick: segura a tecla de emote (B) e, depois que a roda abre,
    move o mouse na direcao do joystick. Soltou: solta a tecla (usa o emote)."""

    def __init__(self, kb, cfg):
        self.kb = kb
        self.key = cfg.get("key", "b")
        self.dist = cfg.get("mouse_distance", 300)
        self.delay = cfg.get("open_delay_ms", 80) / 1000.0
        self.open = False
        self.opened_at = 0.0
        self.target = (0, 0)
        self.moved = (0, 0)

    def update(self, active, now):
        dx = (1 if active.get("joy_right") else 0) - (1 if active.get("joy_left") else 0)
        dy = (1 if active.get("joy_down") else 0) - (1 if active.get("joy_up") else 0)
        if dx or dy:
            n = (dx * dx + dy * dy) ** 0.5
            self.target = (round(dx / n * self.dist), round(dy / n * self.dist))
            if not self.open:
                self.kb.press(self.key)
                self.open = True
                self.opened_at = now
                self.moved = (0, 0)
        elif self.open:
            self._apply()           # garante que o mouse chegou antes de soltar
            self.kb.release(self.key)
            self.open = False

    def _apply(self):
        mx, my = self.target[0] - self.moved[0], self.target[1] - self.moved[1]
        self.kb.mouse_move(mx, my)
        self.moved = self.target

    def tick(self, now):
        if self.open and now - self.opened_at >= self.delay and self.target != self.moved:
            self._apply()

    def reset(self):
        if self.open:
            self.kb.release(self.key)
            self.open = False


# ----------------------------------------------------------------------------
# Tradutores: estado da guitarra -> teclas
# ----------------------------------------------------------------------------
class Mapper:
    """Modo "direct" (Clone Hero): cada botao segurado = tecla segurada."""

    def __init__(self, kb, keys, emote=None):
        self.kb = kb
        self.keys = keys
        self.pending = []   # (quando, tecla) para re-apertos atrasados
        self.emote = emote

    def key(self, action):
        return self.keys.get(action) or ""

    def set_action(self, action, active):
        k = self.key(action)
        if not k:
            return
        if active:
            self.kb.press(k)
        elif not self._shared_active(k):
            self.kb.release(k)

    def _shared_active(self, k):
        # mesma tecla em 2 acoes (ex: minus e tilt = espaco): so solta se nenhuma estiver ativa
        return any(self.key(a) == k and self.active.get(a) for a in self.active)

    def update(self, active, now):
        self.active = active
        for action, on in active.items():
            self.set_action(action, on)
        if self.emote:
            self.emote.update(active, now)

    def tick(self, now):
        if self.emote:
            self.emote.tick(now)
        due = [p for p in self.pending if p[0] <= now]
        self.pending = [p for p in self.pending if p[0] > now]
        for _, k in due:
            self.kb.press(k)


class StrumMapper(Mapper):
    """Modo "strum" (Fortnite Festival no teclado): os trastes so viram tecla
    quando voce palheta. A tecla fica segurada enquanto o traste estiver
    segurado (para notas longas)."""

    def __init__(self, kb, keys, grace_ms, emote=None):
        super().__init__(kb, keys, emote)
        self.grace = grace_ms / 1000.0
        self.prev = {}
        self.last_strum = -1.0
        self.armed = set()   # trastes "valendo" desde a ultima palhetada

    def update(self, active, now):
        self.active = active
        strum = active.get("strum_up") or active.get("strum_down")
        prev_strum = self.prev.get("strum_up") or self.prev.get("strum_down")

        if strum and not prev_strum:
            self.last_strum = now
            for f in FRETS:
                if not active.get(f):
                    continue
                k = self.key(f)
                if not k:
                    continue
                if k in self.kb.down:           # ja segurada: solta e aperta de novo
                    self.kb.release(k)
                    self.pending.append((now + RETAP_GAP, k))
                else:
                    self.kb.press(k)
                self.armed.add(f)

        for f in FRETS:
            k = self.key(f)
            if not k:
                continue
            if active.get(f) and not self.prev.get(f) and now - self.last_strum <= self.grace:
                self.kb.press(k)    # acorde apertado um pouquinho depois da palhetada
                self.armed.add(f)
            if not active.get(f) and f in self.armed:
                self.armed.discard(f)
                self.pending = [p for p in self.pending if p[1] != k]
                self.kb.release(k)

        for action, on in active.items():
            if action in FRETS:
                continue
            self.set_action(action, on)
        if self.emote:
            self.emote.update(active, now)
        self.prev = dict(active)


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


def decode(data, cfg):
    magic, ver, player, buttons, whammy, flags, pitch, roll, seq = PACKET.unpack(data)
    active = {name: bool(buttons & (1 << i)) for i, name in enumerate(BUTTON_BITS)}
    if flags & 4:
        # o Wii foi calibrado (1 + 2 no Wiimote): ele mesmo diz se esta inclinada
        active["tilt"] = bool(flags & 2)
    else:
        tilt_val = pitch if cfg.get("tilt_axis", "pitch") == "pitch" else roll
        th = cfg.get("tilt_threshold", 45)
        active["tilt"] = tilt_val >= th if th >= 0 else tilt_val <= th
    active["whammy"] = whammy >= cfg.get("whammy_threshold", 60)
    return player, seq, flags, whammy, pitch, roll, active


def newer(seq, last):
    return last is None or ((seq - last) & 0xFFFFFFFF) < 0x80000000 and seq != last


def main():
    here = os.path.dirname(os.path.abspath(sys.argv[0]))
    ap = argparse.ArgumentParser(description="WiiGuitar Link - receptor do PC")
    ap.add_argument("wii_ip", nargs="?", help="IP mostrado na tela do Wii")
    ap.add_argument("-p", "--profile", default="clonehero", help="clonehero ou fortnite")
    ap.add_argument("-c", "--config", default=os.path.join(here, "config.json"))
    ap.add_argument("--player", type=int, help="qual Wiimote usar (1-4)")
    ap.add_argument("--monitor", action="store_true", help="so mostra os valores, sem apertar teclas")
    ap.add_argument("--dry-run", action="store_true", help="mostra as teclas em vez de aperta-las")
    args = ap.parse_args()

    cfg = load_config(args.config)
    wii_ip = args.wii_ip or cfg.get("wii_ip") or input("IP do Wii (aparece na TV): ")
    wii_ip = wii_ip.strip().split(":")[0]   # aceita "192.168.0.50:4242"
    if args.profile not in cfg["profiles"]:
        sys.exit(f"Perfil '{args.profile}' nao existe. Opcoes: {', '.join(cfg['profiles'])}")
    prof = cfg["profiles"][args.profile]
    player = (args.player or cfg.get("player", 1)) - 1

    kb = Keyboard(dry_run=args.dry_run)
    emote = EmoteWheel(kb, prof["emote_wheel"]) if prof.get("emote_wheel") else None
    if prof.get("mode") == "strum":
        mapper = StrumMapper(kb, prof["keys"], cfg.get("strum_grace_ms", 40), emote)
    else:
        mapper = Mapper(kb, prof["keys"], emote)

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", 4243))   # o Wii envia para a porta 4243
    sock.settimeout(0.005)
    wii = (wii_ip, PORT)

    print(f"WiiGuitar Link -> Wii {wii_ip}:{PORT} | perfil '{args.profile}' | jogador {player + 1}")
    if args.monitor:
        print("Modo monitor: nenhuma tecla sera apertada.")
    print("Ctrl+C para sair.\n")

    last_hello = 0.0
    last_packet = None
    last_seq = None
    connected = False
    last_monitor = ""

    try:
        while True:
            now = time.monotonic()
            if now - last_hello >= HELLO_INTERVAL:
                try:
                    sock.sendto(b"WGHI", wii)
                except OSError as e:
                    print(f"Erro ao enviar para o Wii: {e}")
                last_hello = now

            try:
                data, addr = sock.recvfrom(64)
            except socket.timeout:
                data = None
            except ConnectionResetError:   # Windows: ICMP "porta inalcancavel"
                data = None

            now = time.monotonic()
            if data and len(data) == PACKET.size and data[:4] == b"WGTR":
                pl, seq, flags, whammy, pitch, roll, active = decode(data, cfg)
                if pl == player and newer(seq, last_seq):
                    last_seq = seq
                    last_packet = now
                    if not connected:
                        print("Conectado ao Wii!" + ("" if flags & 1 else " (guitarra nao detectada no Wiimote)"))
                        connected = True
                    if args.monitor:
                        on = " ".join(a for a, v in active.items() if v)
                        line = f"pitch={pitch:4d} roll={roll:4d} whammy={whammy:3d} | {on}"
                        if line != last_monitor:
                            print(line)
                            last_monitor = line
                    else:
                        mapper.update(active, now)

            if not args.monitor:
                mapper.tick(now)

            if connected and last_packet and now - last_packet > RELEASE_TIMEOUT:
                if mapper.emote:
                    mapper.emote.reset()
                kb.release_all()
                mapper.pending.clear()
                print("Sem sinal do Wii... (teclas soltas)")
                connected = False
                last_seq = None
    except KeyboardInterrupt:
        pass
    finally:
        kb.release_all()
        print("\nSaindo.")


if __name__ == "__main__":
    main()
