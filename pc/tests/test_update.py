"""Testes da atualizacao do app do Wii pela rede (--update).
Um "Wii falso" em uma thread faz o mesmo que o main.c: recebe a oferta,
baixa por TCP, confere o CRC e responde."""
import os
import socket
import struct
import subprocess
import sys
import threading
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PC = os.path.dirname(HERE)
ROOT = os.path.dirname(PC)
sys.path.insert(0, PC)

import wiiguitar_receiver as r  # noqa: E402

BASE = 48000


def fake_dol(size=4096):
    """Cabecalho DOL minimo e valido: 1 secao de texto."""
    h = bytearray(size)
    struct.pack_into(">I", h, 0x00, 0x100)            # offset do texto 0
    struct.pack_into(">I", h, 0x48, 0x80004000)       # endereco
    struct.pack_into(">I", h, 0x90, size - 0x100)     # tamanho
    struct.pack_into(">I", h, 0xE0, 0x80004000)       # entrada
    for i in range(0x100, size):
        h[i] = (i * 7) & 0xFF
    return bytes(h)


class FakeWii(threading.Thread):
    def __init__(self, wii_port, pc_port, upd_port, answer="accept", corrupt=False, drop_after=None):
        super().__init__(daemon=True)
        self.wii_port, self.pc_port, self.upd_port = wii_port, pc_port, upd_port
        self.answer, self.corrupt, self.drop_after = answer, corrupt, drop_after
        self.received = None
        self.offer = None
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", wii_port))
        self.sock.settimeout(10)

    def run(self):
        try:
            while True:
                msg, addr = self.sock.recvfrom(64)
                if msg[:4] == b"WGUO":
                    break
            self.offer = msg
            version = msg[4:20].rstrip(b"\0").decode()
            size, crc = struct.unpack(">II", msg[20:28])
            self.version, self.size, self.crc = version, size, crc
            pc = (addr[0], self.pc_port)
            if self.answer == "decline":
                self.sock.sendto(b"WGUN", pc)
                return
            if self.answer == "silent":
                return
            tcp = socket.create_connection((addr[0], self.upd_port), timeout=10)
            tcp.sendall(b"WGUG")
            buf = b""
            while len(buf) < size:
                chunk = tcp.recv(65536)
                if not chunk:
                    break
                buf += chunk
                if self.drop_after and len(buf) >= self.drop_after:
                    break
            tcp.close()
            if self.corrupt:
                buf = b"X" + buf[1:]
            self.received = buf
            if len(buf) != size:
                self.sock.sendto(b"WGUEA conexao caiu no meio", pc)
            elif zlib.crc32(buf) != crc:
                self.sock.sendto(b"WGUEArquivo corrompido (CRC nao bate)", pc)
            else:
                self.sock.sendto(b"WGUK", pc)
        finally:
            self.sock.close()


class UpdateTests(unittest.TestCase):
    n = 0

    def ports(self):
        UpdateTests.n += 1
        b = BASE + UpdateTests.n * 10
        return b, b + 1, b + 2   # wii, pc, upd

    def run_case(self, data, timeout=8, **kw):
        wii_port, pc_port, upd_port = self.ports()
        wii = FakeWii(wii_port, pc_port, upd_port, **kw)
        wii.start()
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind(("127.0.0.1", pc_port))
        sock.settimeout(0.01)
        logs = []
        try:
            rc = r.run_update(sock, ("127.0.0.1", wii_port), data, "1.1.1", upd_port, timeout, logs.append)
        finally:
            sock.close()
        wii.join(5)
        return rc, wii, logs

    def test_install_ok(self):
        data = fake_dol(300_000)
        rc, wii, logs = self.run_case(data)
        self.assertEqual(rc, 0, logs)
        self.assertEqual(wii.received, data)
        self.assertEqual(wii.version, "1.1.1")
        self.assertEqual(wii.crc, zlib.crc32(data))
        self.assertTrue(any("Atualizado" in m for m in logs))

    def test_declined_on_tv(self):
        rc, _, logs = self.run_case(fake_dol(), answer="decline")
        self.assertEqual(rc, 2)
        self.assertTrue(any("recusada" in m for m in logs))

    def test_wii_reports_crc_error(self):
        rc, _, logs = self.run_case(fake_dol(), corrupt=True)
        self.assertEqual(rc, 1)
        self.assertTrue(any("CRC" in m and "antiga continua" in m for m in logs), logs)

    def test_connection_dropped(self):
        rc, _, logs = self.run_case(fake_dol(200_000), drop_after=50_000)
        self.assertEqual(rc, 1)
        self.assertTrue(any("caiu" in m for m in logs), logs)

    def test_timeout_when_nobody_answers(self):
        rc, _, logs = self.run_case(fake_dol(), timeout=1.5, answer="silent")
        self.assertEqual(rc, 3)
        self.assertTrue(any("Tempo esgotado" in m for m in logs))

    def test_offer_layout(self):
        data = fake_dol()
        o = r.make_offer("1.1.1", data)
        self.assertEqual(len(o), 28)
        self.assertEqual(o[:4], b"WGUO")
        self.assertEqual(o[4:20], b"1.1.1" + b"\0" * 11)
        self.assertEqual(struct.unpack(">II", o[20:]), (len(data), zlib.crc32(data)))
        self.assertEqual(r.make_offer("uma-versao-muito-longa", data)[19], 0)   # sempre termina em zero

    def test_dol_check(self):
        self.assertTrue(r.dol_looks_valid(fake_dol()))
        self.assertFalse(r.dol_looks_valid(b"oi"))
        self.assertFalse(r.dol_looks_valid(bytes(4096)))                      # entrada 0
        bad = bytearray(fake_dol())
        struct.pack_into(">I", bad, 0x90, 999999)                              # secao maior que o arquivo
        self.assertFalse(r.dol_looks_valid(bytes(bad)))
        png = os.path.join(ROOT, "docs", "interface.png")
        with open(png, "rb") as f:
            self.assertFalse(r.dol_looks_valid(f.read()))

    def test_real_boot_dol_is_valid(self):
        path = os.path.join(ROOT, "wii", "boot.dol")
        if not os.path.exists(path):
            self.skipTest("wii/boot.dol nao compilado")
        with open(path, "rb") as f:
            self.assertTrue(r.dol_looks_valid(f.read()))
        with open(os.path.join(ROOT, "wii", "meta.xml"), encoding="utf-8") as f:
            meta = f.read()
        version = meta.split("<version>")[1].split("</version>")[0]
        self.assertEqual(r.dol_version(path), version)

    def test_cli_refuses_non_dol(self):
        png = os.path.join(ROOT, "docs", "interface.png")
        res = subprocess.run([sys.executable, os.path.join(PC, "wiiguitar_receiver.py"), "127.0.0.1",
                              "--port", str(BASE + 900), "--update", png],
                             capture_output=True, text=True, encoding="utf-8", timeout=20)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("nao parece um boot.dol", res.stderr + res.stdout)

    def test_cli_end_to_end(self):
        wii_port, pc_port, upd_port = self.ports()
        data = fake_dol(100_000)
        tmp = os.path.join(HERE, "_tmp_boot.dol")
        with open(tmp, "wb") as f:
            f.write(data)
        wii = FakeWii(wii_port, pc_port, upd_port)
        wii.start()
        try:
            res = subprocess.run([sys.executable, os.path.join(PC, "wiiguitar_receiver.py"), "127.0.0.1",
                                  "--port", str(pc_port), "--wii-port", str(wii_port),
                                  "--upd-port", str(upd_port), "--update", tmp, "--duration", "10"],
                                 capture_output=True, text=True, encoding="utf-8", timeout=30)
        finally:
            os.remove(tmp)
        wii.join(5)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertEqual(wii.received, data)
        self.assertEqual(wii.version, "?")   # sem meta.xml ao lado


if __name__ == "__main__":
    unittest.main()
