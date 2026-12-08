"""Simula o Wii no proprio PC, para testar o receptor sem o console.
Uso: python fake_wii.py [--loss 0.2]   e em outro terminal:
     python wiiguitar_receiver.py 127.0.0.1 -p fortnite --dry-run

--loss descarta essa fracao dos pacotes (simula Wi-Fi ruim).
"""
import argparse
import random
import socket
import struct
import time

HEADER = struct.Struct(">4sBBHBBhhI")
G, R, Y, B, O, UP, DOWN = 1, 2, 4, 8, 16, 32, 64
STRUM = UP | DOWN
REPEATS = 2
REPEAT_MS = 4
HEARTBEAT_MS = 25


class WiiSim:
    """Gera os pacotes como o app do Wii (protocolo v2): cada mudanca vai
    1 + REPEATS vezes com a mesma sequencia, e o estado e reenviado a cada
    HEARTBEAT_MS. Os tempos sao em ms."""

    def __init__(self, player=0, version=2):
        self.player = player
        self.version = version
        self.buttons = 0
        self.whammy = 0
        self.flags = 1
        self.pitch = self.roll = 0
        self.seq = 0
        self.strum_count = 0
        self.strum_info = 0
        self.last_send = -1e9

    def packet(self):
        p = HEADER.pack(b"WGTR", self.version, self.player, self.buttons, self.whammy,
                        self.flags, self.pitch, self.roll, self.seq)
        if self.version >= 2:
            p += bytes([self.strum_count & 0xFF, self.strum_info])
        return p

    def set(self, buttons, t):
        """Muda os botoes no instante t; devolve [(t, pacote), ...]."""
        if (buttons & STRUM) and not (self.buttons & STRUM):
            self.strum_count = (self.strum_count + 1) & 0xFF
            self.strum_info = (buttons & 0x1F) | (0x80 if buttons & UP else 0)
        if buttons == self.buttons:
            return []
        self.buttons = buttons
        pkt = self.packet()
        self.seq += 1
        self.last_send = t
        return [(t + i * REPEAT_MS, pkt) for i in range(REPEATS + 1)]

    def heartbeat(self, t):
        if t - self.last_send < HEARTBEAT_MS:
            return []
        pkt = self.packet()
        self.seq += 1
        self.last_send = t
        return [(t, pkt)]


# (duracao em s, botoes)
SCRIPT = [
    (0.3, 0),
    (0.2, G),            # segura verde sem palhetar
    (0.1, G | DOWN),     # palheta -> verde
    (0.3, G),            # nota longa
    (0.1, G | R | UP),   # palheta de novo com acorde
    (0.2, G | R),
    (0.2, 0),            # solta tudo
    (0.02, DOWN),        # palheta sem traste
    (0.03, DOWN | Y),    # amarelo logo depois (janela de tolerancia)
    (0.2, Y),
    (0.3, 0),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--loss", type=float, default=0.0, help="fracao de pacotes perdidos (0-1)")
    ap.add_argument("--port", type=int, default=4242)
    ap.add_argument("--repeat", type=int, default=1, help="quantas vezes tocar o roteiro")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", args.port))
    print(f"Esperando o receptor mandar WGHI na porta {args.port}...")
    _, (pc_ip, _) = sock.recvfrom(16)
    pc = (pc_ip, 4243)
    print("Receptor:", pc)

    wii = WiiSim()
    t0 = time.monotonic()
    lost = sent = 0

    def ms():
        return (time.monotonic() - t0) * 1000

    def send_all(pkts):
        nonlocal lost, sent
        for when, pkt in pkts:
            while ms() < when:
                time.sleep(0.0005)
            sent += 1
            if random.random() < args.loss:
                lost += 1
                continue
            sock.sendto(pkt, pc)

    for _ in range(args.repeat):
        for dur, buttons in SCRIPT:
            print(f"--- botoes={buttons:07b}")
            send_all(wii.set(buttons, ms()))
            end = ms() + dur * 1000
            while ms() < end:
                send_all(wii.heartbeat(ms()))
                time.sleep(0.002)
    print(f"Fim: {sent} pacotes, {lost} descartados de proposito. "
          "O receptor deve soltar as teclas em 0,5 s.")
    time.sleep(1)


if __name__ == "__main__":
    main()
