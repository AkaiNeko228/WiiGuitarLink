"""Simula o Wii no proprio PC, para testar o receptor sem o console.
Uso: python fake_wii.py   e em outro terminal:
     python wiiguitar_receiver.py 127.0.0.1 -p fortnite --dry-run
"""
import socket
import struct
import time

PACKET = struct.Struct(">4sBBHBBhhI")
G, R, Y, B, O, UP, DOWN = 1, 2, 4, 8, 16, 32, 64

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

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.bind(("0.0.0.0", 4242))
print("Esperando o receptor mandar WGHI na porta 4242...")
_, (pc_ip, _) = sock.recvfrom(16)
pc = (pc_ip, 4243)
print("Receptor:", pc)
seq = 0
for dur, buttons in SCRIPT:
    print(f"--- botoes={buttons:07b}")
    end = time.monotonic() + dur
    while time.monotonic() < end:
        sock.sendto(PACKET.pack(b"WGTR", 1, 0, buttons, 0, 1, 0, 0, seq), pc)
        seq += 1
        time.sleep(0.01)
print("Fim (o receptor deve soltar as teclas em 0,5 s).")
time.sleep(1)
