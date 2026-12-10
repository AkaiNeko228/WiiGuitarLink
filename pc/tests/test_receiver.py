"""Bateria de testes do receptor do PC.
Rodar na pasta pc:  python -m unittest discover -s tests -v
"""
import os
import random
import socket
import struct
import subprocess
import sys
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PC = os.path.dirname(HERE)
sys.path.insert(0, PC)

import wiiguitar_receiver as r  # noqa: E402
from fake_wii import WiiSim, G, R, Y, B, O, UP, DOWN  # noqa: E402

FORTNITE = {"green": "d", "red": "f", "yellow": "j", "blue": "k", "orange": "l",
            "strum_up": "", "strum_down": "", "plus": "escape", "minus": "space",
            "tilt": "space", "whammy": ""}
CLONEHERO = {"green": "a", "red": "s", "yellow": "j", "blue": "k", "orange": "l",
             "strum_up": "up", "strum_down": "down", "plus": "enter", "minus": "space",
             "tilt": "space", "whammy": "w"}
CFG = {"tilt_axis": "pitch", "tilt_threshold": 45, "whammy_threshold": 60}
MS = 0.001


class Recorder:
    """Saida falsa: guarda (tempo, tecla, apertada) e confere coerencia."""

    def __init__(self):
        self.events = []
        self.now = 0.0
        self.state = {}

    def key(self, name, down):
        assert self.state.get(name, False) != down, f"{name}: {'aperta' if down else 'solta'} repetido"
        self.state[name] = down
        self.events.append((self.now, name, down))

    def mouse(self, dx, dy):  # noqa: F811 (sobrescrito no __init__)
        pass

    def presses(self, name):
        return [t for t, n, d in self.events if n == name and d]

    def releases(self, name):
        return [t for t, n, d in self.events if n == name and not d]


class Rec(Recorder):
    def __init__(self):
        super().__init__()
        self.moves = []

    def mouse(self, dx, dy):
        self.moves.append((self.now, dx, dy))


def kb_with(rec, hold=0.025, gap=0.020):
    return r.Keyboard(rec, hold, gap)


def act(buttons, **extra):
    a = {name: bool(buttons & (1 << i)) for i, name in enumerate(r.BUTTON_BITS)}
    a["tilt"] = extra.get("tilt", False)
    a["whammy"] = extra.get("whammy", False)
    return a


class Driver:
    """Leva uma sequencia de estados (tempo ms, botoes) do WiiSim ate o mapper,
    passando por um canal com perda/duplicacao/atraso, com tick a cada 1 ms."""

    def __init__(self, keys=FORTNITE, mode="strum", loss=0.0, dup=0.0, jitter_ms=0, seed=1,
                 version=2, emote=None):
        self.rec = Rec()
        prof = {"mode": mode, "keys": keys}
        if emote:
            prof["emote_wheel"] = emote
        self.mapper = r.make_mapper(prof, {"strum_grace_ms": 40, "min_hold_ms": 25, "retap_gap_ms": 20},
                                    self.rec)
        self.link = r.Link()
        self.sim = WiiSim(version=version)
        self.rng = random.Random(seed)
        self.loss, self.dup, self.jitter = loss, dup, jitter_ms
        self.inbox = []   # (chegada ms, pacote)

    def _send(self, pkts):
        for t, p in pkts:
            if self.rng.random() < self.loss:
                continue
            copies = 2 if self.rng.random() < self.dup else 1
            for _ in range(copies):
                self.inbox.append((t + self.rng.uniform(0, self.jitter), p))

    def run(self, timeline, end_ms=None):
        """timeline: lista de (ms, botoes) em ordem."""
        timeline = list(timeline)
        end = end_ms if end_ms is not None else timeline[-1][0] + 300
        i = 0
        t = 0
        while t <= end:
            while i < len(timeline) and timeline[i][0] <= t:
                self._send(self.sim.set(timeline[i][1], t))
                i += 1
            self._send(self.sim.heartbeat(t))
            self.inbox.sort(key=lambda x: x[0])
            now = t * MS
            self.rec.now = now
            while self.inbox and self.inbox[0][0] <= t:
                _, data = self.inbox.pop(0)
                p = r.parse(data)
                n = self.link.accept(p)
                if n is not None:
                    self.mapper.update(r.actions(p, CFG), now, n, p.strum_info)
            self.mapper.tick(now)
            t += 1
        return self.rec


# ---------------------------------------------------------------- Keyboard
class KeyboardTests(unittest.TestCase):
    def setUp(self):
        self.rec = Rec()
        self.kb = kb_with(self.rec)

    def at(self, t):
        self.rec.now = t
        return t

    def test_press_release_normal(self):
        self.kb.press("a", self.at(0))
        self.kb.release("a", self.at(0.1))
        self.assertEqual(self.rec.events, [(0, "a", True), (0.1, "a", False)])

    def test_min_hold(self):
        self.kb.press("a", self.at(0))
        self.kb.release("a", self.at(0.005))
        self.assertEqual(self.rec.releases("a"), [])
        self.kb.tick(self.at(0.024))
        self.assertEqual(self.rec.releases("a"), [])
        self.kb.tick(self.at(0.025))
        self.assertEqual(self.rec.releases("a"), [0.025])

    def test_retap_gap(self):
        self.kb.press("a", self.at(0))
        self.kb.retap("a", self.at(0.1))
        self.assertEqual(self.rec.releases("a"), [0.1])
        self.assertEqual(self.rec.presses("a"), [0])
        self.kb.tick(self.at(0.119))
        self.assertEqual(len(self.rec.presses("a")), 1)
        self.kb.tick(self.at(0.120))
        self.assertEqual(self.rec.presses("a"), [0, 0.12])

    def test_retap_respects_min_hold_first(self):
        self.kb.press("a", self.at(0))
        self.kb.retap("a", self.at(0.010))
        for ms in range(10, 80):
            self.kb.tick(self.at(ms * MS))
        self.assertEqual(self.rec.releases("a"), [0.025])
        self.assertAlmostEqual(self.rec.presses("a")[1], 0.045)

    def test_double_tap_never_merges(self):
        # toque, solta e toque de novo bem rapido: o jogo tem que ver 2 apertos
        self.kb.press("a", self.at(0))
        self.kb.release("a", self.at(0.002))
        self.kb.press("a", self.at(0.004))
        self.kb.release("a", self.at(0.006))
        for ms in range(0, 200):
            self.kb.tick(self.at(ms * MS))
        self.assertEqual(len(self.rec.presses("a")), 2)
        self.assertEqual(len(self.rec.releases("a")), 2)

    def test_duplicate_requests_ignored(self):
        for i in range(5):
            self.kb.press("a", self.at(i * MS))
        self.assertEqual(len(self.rec.presses("a")), 1)
        self.assertFalse(self.kb.busy())

    def test_tap(self):
        self.kb.tap("a", self.at(0))
        for ms in range(0, 60):
            self.kb.tick(self.at(ms * MS))
        self.assertEqual(self.rec.presses("a"), [0])
        self.assertEqual(self.rec.releases("a"), [0.025])

    def test_release_all_clears_queue(self):
        self.kb.press("a", self.at(0))
        self.kb.retap("a", self.at(0.005))
        self.kb.release_all(self.at(0.006))
        for ms in range(6, 100):
            self.kb.tick(self.at(ms * MS))
        self.assertFalse(self.kb.is_down("a"))
        self.assertEqual(len(self.rec.presses("a")), 1)

    def test_empty_key_ignored(self):
        self.kb.press("", 0)
        self.kb.retap("", 0)
        self.assertEqual(self.rec.events, [])


# ---------------------------------------------------------------- pacotes
class PacketTests(unittest.TestCase):
    def test_parse_v1(self):
        data = r.HEADER.pack(b"WGTR", 1, 2, 0x1234, 99, 5, -10, 20, 7)
        p = r.parse(data)
        self.assertEqual((p.version, p.player, p.buttons, p.whammy, p.flags, p.pitch, p.roll, p.seq),
                         (1, 2, 0x1234, 99, 5, -10, 20, 7))
        self.assertIsNone(p.strum_count)

    def test_parse_v2(self):
        data = r.HEADER.pack(b"WGTR", 2, 0, 0, 0, 1, 0, 0, 1) + bytes([200, 0x83])
        p = r.parse(data)
        self.assertEqual((p.strum_count, p.strum_info), (200, 0x83))

    def test_parse_invalid(self):
        self.assertIsNone(r.parse(b"WGHI"))
        self.assertIsNone(r.parse(b"XXXX" + bytes(14)))
        self.assertIsNone(r.parse(b"WGTR" + bytes(15)))
        self.assertIsNone(r.parse(b""))

    def test_actions_tilt_config(self):
        p = r.parse(r.HEADER.pack(b"WGTR", 1, 0, 0, 0, 1, 50, 0, 0))
        self.assertTrue(r.actions(p, CFG)["tilt"])
        p.pitch = 44
        self.assertFalse(r.actions(p, CFG)["tilt"])
        self.assertTrue(r.actions(p, {"tilt_axis": "roll", "tilt_threshold": -30} | {"x": 1})["tilt"] is False)
        p.roll = -31
        self.assertTrue(r.actions(p, {"tilt_axis": "roll", "tilt_threshold": -30})["tilt"])

    def test_actions_tilt_from_wii_when_calibrated(self):
        p = r.parse(r.HEADER.pack(b"WGTR", 1, 0, 0, 0, 1 | 4 | 2, -80, 0, 0))
        self.assertTrue(r.actions(p, CFG)["tilt"])       # pitch baixo, mas o Wii diz inclinada
        p.flags = 1 | 4
        p.pitch = 90
        self.assertFalse(r.actions(p, CFG)["tilt"])

    def test_actions_whammy_and_bits(self):
        p = r.parse(r.HEADER.pack(b"WGTR", 1, 0, (1 << 0) | (1 << 15), 60, 1, 0, 0, 0))
        a = r.actions(p, CFG)
        self.assertTrue(a["green"] and a["wm_1"] and a["whammy"])
        self.assertFalse(a["red"])
        p.whammy = 59
        self.assertFalse(r.actions(p, CFG)["whammy"])

    def test_newer_wraparound(self):
        self.assertTrue(r.newer(0, None))
        self.assertTrue(r.newer(5, 4))
        self.assertFalse(r.newer(4, 4))
        self.assertFalse(r.newer(3, 4))
        self.assertTrue(r.newer(0, 0xFFFFFFFF))
        self.assertTrue(r.newer(2, 0xFFFFFFFE))

    def test_parse_player(self):
        self.assertIsNone(r.parse_player("auto"))
        self.assertIsNone(r.parse_player(None))
        self.assertEqual(r.parse_player(1), 0)
        self.assertEqual(r.parse_player("4"), 3)
        with self.assertRaises(ValueError):
            r.parse_player(5)


def pkt(seq, buttons=0, count=None, info=0, version=2):
    d = r.HEADER.pack(b"WGTR", version, 0, buttons, 0, 1, 0, 0, seq)
    if count is not None:
        d += bytes([count & 0xFF, info])
    return r.parse(d)


class LinkTests(unittest.TestCase):
    def test_duplicates_and_old_ignored(self):
        link = r.Link()
        self.assertEqual(link.accept(pkt(10, count=0)), 0)
        self.assertIsNone(link.accept(pkt(10, count=0)))
        self.assertIsNone(link.accept(pkt(9, count=0)))
        self.assertEqual(link.dupes, 2)

    def test_loss_counted(self):
        link = r.Link()
        link.accept(pkt(1, count=0))
        link.accept(pkt(5, count=0))
        self.assertEqual(link.lost, 3)
        self.assertIn("perdidos", link.summary())

    def test_strum_seen(self):
        link = r.Link()
        link.accept(pkt(1, count=0))
        self.assertEqual(link.accept(pkt(2, DOWN, count=1)), 1)
        self.assertEqual(link.accept(pkt(3, DOWN, count=1)), 0)
        self.assertEqual(link.recovered, 0)

    def test_strum_recovered_when_press_packet_lost(self):
        link = r.Link()
        link.accept(pkt(1, count=0))
        self.assertEqual(link.accept(pkt(3, 0, count=1, info=G)), 1)   # so chegou a soltura
        self.assertEqual(link.recovered, 1)

    def test_counter_wrap(self):
        link = r.Link()
        link.accept(pkt(1, count=255))
        self.assertEqual(link.accept(pkt(2, DOWN, count=0)), 1)

    def test_big_jump_resyncs(self):
        link = r.Link()
        link.accept(pkt(1, count=10))
        self.assertEqual(link.accept(pkt(2, 0, count=80)), 0)

    def test_v1_uses_edges(self):
        link = r.Link()
        link.accept(pkt(1, 0, version=1))
        self.assertEqual(link.accept(pkt(2, UP, version=1)), 1)
        self.assertEqual(link.accept(pkt(3, UP, version=1)), 0)
        self.assertEqual(link.accept(pkt(4, 0, version=1)), 0)
        self.assertEqual(link.accept(pkt(5, DOWN, version=1)), 1)

    def test_stats_packet(self):
        link = r.Link()
        link.accept(pkt(1, count=0))
        link.accept(pkt(4, 0, count=1, info=G))
        data = link.stats_packet()
        self.assertEqual(len(data), 20)
        self.assertEqual(data[:4], b"WGST")
        self.assertEqual(struct.unpack(">IIII", data[4:]), (2, 2, 1, 0xFFFFFFFF))
        self.assertEqual(struct.unpack(">I", link.stats_packet(12.6)[16:])[0], 13)
        self.assertEqual(struct.unpack(">I", link.stats_packet(123456)[16:])[0], 9999)

    def test_pinger_measures_round_trip(self):
        pg = r.Pinger()
        self.assertIn("sem resposta", pg.summary())
        ping = pg.make(10.0)
        self.assertEqual(ping[:4], b"WGPI")
        self.assertEqual(len(ping), 8)
        self.assertAlmostEqual(pg.reply(b"WGPO" + ping[4:], 10.012), 12.0, places=3)
        self.assertIsNone(pg.reply(b"WGPO" + ping[4:], 10.02))      # resposta repetida
        self.assertIsNone(pg.reply(b"WGPOxx", 10.02))              # tamanho errado
        p2 = pg.make(11.0)
        pg.reply(b"WGPO" + p2[4:], 11.030)
        self.assertAlmostEqual(pg.rtt, 12 * 0.7 + 30 * 0.3, places=3)
        self.assertAlmostEqual(pg.best, 12.0, places=3)
        self.assertAlmostEqual(pg.worst, 30.0, places=3)
        self.assertIn("latencia", pg.summary())

    def test_live_line(self):
        link = r.Link()
        link.accept(pkt(1, count=0))
        link.accept(pkt(3, count=0))
        self.assertEqual(link.live(None, 0),
                         "pacotes 2  perdidos 1 (33.3%)  recuperadas 0  latencia -- ms  quedas 0")
        self.assertIn("latencia 21 ms  quedas 2", link.live(20.6, 2))

    def test_pinger_forgets_old_pings(self):
        pg = r.Pinger()
        first = pg.make(0.0)
        for i in range(20):
            pg.make(i + 1.0)
        self.assertLessEqual(len(pg.sent), r.Pinger.KEEP)
        self.assertIsNone(pg.reply(b"WGPO" + first[4:], 30.0))

    def test_session_summary(self):
        link = r.Link()
        link.accept(pkt(1, count=0))
        text = r.session_summary(125, 250, link, r.Pinger())
        self.assertIn("2 min 05 s", text)
        self.assertIn("250 palhetadas (120 por minuto)", text)
        self.assertNotIn("quedas", text)
        text = r.session_summary(125, 250, link, r.Pinger(), [2.0, 14.5])
        self.assertIn("quedas do Wi-Fi: 2 (maior 14.5 s, total 16.5 s)", text)

    def test_reset_accepts_restarted_wii(self):
        link = r.Link()
        link.accept(pkt(5000, count=50))
        link.reset()
        self.assertEqual(link.accept(pkt(0, count=0)), 0)


# ---------------------------------------------------------------- mappers
class StrumModeTests(unittest.TestCase):
    def test_fret_without_strum_does_nothing(self):
        rec = Driver().run([(0, 0), (50, G), (300, 0)])
        self.assertEqual(rec.presses("d"), [])

    def test_strum_hits_held_fret_and_sustains(self):
        rec = Driver().run([(0, 0), (50, G), (100, G | DOWN), (130, G), (900, 0)])
        self.assertEqual(rec.presses("d"), [0.1])
        self.assertEqual(rec.releases("d"), [0.9])   # nota longa: segurada ate soltar o traste

    def test_chord(self):
        rec = Driver().run([(0, 0), (50, G | R | Y), (100, G | R | Y | UP), (130, G | R | Y), (400, 0)])
        for k in "dfj":
            self.assertEqual(len(rec.presses(k)), 1, k)

    def test_fret_slightly_after_strum_counts(self):
        rec = Driver().run([(0, 0), (100, DOWN), (120, DOWN | B), (160, B), (400, 0)])
        self.assertEqual(len(rec.presses("k")), 1)

    def test_fret_long_after_strum_ignored(self):
        rec = Driver().run([(0, 0), (100, DOWN), (130, 0), (300, B), (500, 0)])
        self.assertEqual(rec.presses("k"), [])

    def test_repeated_strums_same_fret(self):
        tl = [(0, 0), (10, G)]
        for i in range(8):
            t = 100 + i * 90
            tl += [(t, G | DOWN), (t + 30, G)]
        tl.append((900, 0))
        rec = Driver().run(tl)
        presses = rec.presses("d")
        self.assertEqual(len(presses), 8)
        rel = rec.releases("d")
        for p_next in presses[1:]:
            last_rel = max(t for t in rel if t < p_next)
            self.assertGreaterEqual(round((p_next - last_rel) * 1000), 20)

    def test_staccato_short_note_is_visible(self):
        # traste solto 3 ms depois da palhetada: tecla tem que durar >= 25 ms
        rec = Driver().run([(0, 0), (50, G), (100, G | DOWN), (103, DOWN), (120, 0), (300, 0)])
        self.assertEqual(len(rec.presses("d")), 1)
        self.assertGreaterEqual(round((rec.releases("d")[0] - rec.presses("d")[0]) * 1000), 25)

    def test_refret_same_fret_after_quick_release_no_ghost_note(self):
        # bug achado: soltar e apertar o mesmo traste < 40 ms depois da palhetada gerava nota extra
        rec = Driver().run([(0, 0), (50, Y), (100, Y | DOWN), (107, Y), (110, 0), (125, Y), (400, 0)])
        self.assertEqual(len(rec.presses("j")), 1)

    def test_overdrive_shared_key(self):
        d = Driver()
        rec = d.run([(0, 0), (50, 1 << 8), (200, 0), (400, 0)])
        self.assertEqual(rec.presses("space"), [0.05])
        self.assertEqual(rec.releases("space"), [0.2])


class DirectModeTests(unittest.TestCase):
    def test_frets_held_directly(self):
        rec = Driver(keys=CLONEHERO, mode="direct").run([(0, 0), (50, G | O), (200, 0), (400, 0)])
        self.assertEqual(rec.presses("a"), [0.05])
        self.assertEqual(rec.presses("l"), [0.05])
        self.assertEqual(rec.releases("a"), [0.2])

    def test_strum_key(self):
        rec = Driver(keys=CLONEHERO, mode="direct").run([(0, 0), (50, DOWN), (80, 0), (120, UP), (150, 0), (300, 0)])
        self.assertEqual(len(rec.presses("down")), 1)
        self.assertEqual(len(rec.presses("up")), 1)

    def test_shared_space_minus_and_tilt(self):
        d = Driver(keys=CLONEHERO, mode="direct")
        kb = d.mapper.kb
        rec = d.rec
        m = d.mapper
        m.update(act(1 << 8, tilt=True), 0.0)
        m.update(act(0, tilt=True), 0.05)          # soltou o -, ainda inclinada
        self.assertTrue(kb.is_down("space"))
        m.update(act(0, tilt=False), 0.1)
        self.assertFalse(kb.is_down("space"))
        self.assertEqual(len(rec.presses("space")), 1)


# ---------------------------------------------------------------- perda de pacotes
class LossTests(unittest.TestCase):
    def strum_song(self, n=300, seed=7):
        rng = random.Random(seed)
        tl, t, expected = [(0, 0)], 50, []
        for _ in range(n):
            fret = rng.choice([G, R, Y, B, O, G | R, R | Y])
            hold = rng.choice([15, 30, 60, 250])
            tl += [(t, fret), (t + 20, fret | DOWN), (t + 20 + rng.randint(15, 40), fret),
                   (t + 20 + hold, 0)]
            expected.append(fret)
            t += 20 + hold + rng.randint(30, 120)
        return tl, expected

    def check(self, loss, dup=0.0, jitter=0, version=2, n=300, seed=7):
        tl, expected = self.strum_song(n, seed)
        d = Driver(loss=loss, dup=dup, jitter_ms=jitter, seed=seed, version=version)
        rec = d.run(tl)
        keys = dict(zip([G, R, Y, B, O], "dfjkl"))
        want = {k: 0 for k in "dfjkl"}
        for fret in expected:
            for bit, k in keys.items():
                if fret & bit:
                    want[k] += 1
        got = {k: len(rec.presses(k)) for k in "dfjkl"}
        # nada pode ficar preso
        self.assertFalse(any(rec.state.values()), f"teclas presas: {rec.state}")
        return want, got, d.link

    def test_no_loss_exact(self):
        want, got, _ = self.check(0.0)
        self.assertEqual(want, got)

    def test_20pct_loss_all_strums_recovered(self):
        want, got, link = self.check(0.20)
        self.assertEqual(want, got)
        self.assertGreater(link.lost, 0)

    def test_40pct_loss_with_dup_and_jitter(self):
        want, got, link = self.check(0.40, dup=0.2, jitter=6)
        miss = sum(want.values()) - sum(got.values())
        # com 40% de perda e 3 copias quase tudo ainda chega
        self.assertLessEqual(miss / sum(want.values()), 0.01, (want, got, link.summary()))
        self.assertGreaterEqual(sum(want.values()), sum(got.values()))

    def test_v1_wii_loses_notes_v2_does_not(self):
        want1, got1, _ = self.check(0.5, version=1, n=200, seed=3)
        want2, got2, _ = self.check(0.5, version=2, n=200, seed=3)
        self.assertLessEqual(sum(want2.values()) - sum(got2.values()),
                             sum(want1.values()) - sum(got1.values()))

    def test_many_seeds_no_stuck_keys(self):
        for seed in range(10):
            self.check(0.3, dup=0.1, jitter=4, n=60, seed=seed)


# ---------------------------------------------------------------- emotes
JOY_UP, JOY_DOWN, JOY_LEFT, JOY_RIGHT = 1 << 9, 1 << 10, 1 << 11, 1 << 12
EMOTE = {"key": "b", "mouse_distance": 300, "open_delay_ms": 80}


class EmoteTests(unittest.TestCase):
    def test_hold_direction(self):
        rec = Driver(emote=EMOTE).run([(0, 0), (100, JOY_RIGHT), (400, 0), (700, 0)])
        self.assertEqual(rec.presses("b"), [0.1])
        self.assertEqual([(dx, dy) for _, dx, dy in rec.moves], [(300, 0)])
        self.assertAlmostEqual(rec.moves[0][0], 0.18)
        self.assertEqual(len(rec.releases("b")), 1)

    def test_quick_flick_still_selects(self):
        rec = Driver(emote=EMOTE).run([(0, 0), (100, JOY_UP), (120, 0), (600, 0)])
        self.assertEqual([(dx, dy) for _, dx, dy in rec.moves], [(0, -300)])
        rel = rec.releases("b")
        self.assertEqual(len(rel), 1)
        self.assertGreater(rel[0], rec.moves[0][0])        # solta so depois do mouse chegar

    def test_diagonal_normalized(self):
        rec = Driver(emote=EMOTE).run([(0, 0), (100, JOY_UP | JOY_LEFT), (400, 0), (700, 0)])
        _, dx, dy = rec.moves[0]
        self.assertEqual((dx, dy), (-212, -212))

    def test_direction_change_moves_difference(self):
        rec = Driver(emote=EMOTE).run([(0, 0), (100, JOY_UP), (300, JOY_RIGHT), (500, 0), (800, 0)])
        total = (sum(m[1] for m in rec.moves), sum(m[2] for m in rec.moves))
        self.assertEqual(total, (300, 0))
        self.assertEqual(len(rec.presses("b")), 1)


# ---------------------------------------------------------------- config e ponta a ponta
class WindowsTests(unittest.TestCase):
    def test_keep_responsive_runs(self):
        r.keep_responsive()     # sem console/permissao nao pode quebrar


class ConfigTests(unittest.TestCase):
    def test_config_file_loads(self):
        cfg = r.load_config(os.path.join(PC, "config.json"))
        self.assertIn("fortnite", cfg["profiles"])
        self.assertIn("clonehero", cfg["profiles"])
        for prof in cfg["profiles"].values():
            for action in prof["keys"]:
                self.assertTrue(action in r.BUTTON_BITS or action in ("tilt", "whammy"), action)


class EndToEndTests(unittest.TestCase):
    """Roda o receptor de verdade (--dry-run) em portas de teste e manda
    pacotes por UDP, com perda."""

    PC_PORT, WII_PORT = 47243, 47242

    def test_udp_end_to_end(self):
        wii = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        wii.bind(("127.0.0.1", self.WII_PORT))
        wii.settimeout(5)
        proc = subprocess.Popen(
            [sys.executable, "-u", os.path.join(PC, "wiiguitar_receiver.py"), "127.0.0.1",
             "-p", "fortnite", "--dry-run", "--port", str(self.PC_PORT),
             "--wii-port", str(self.WII_PORT), "--duration", "4"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8")
        try:
            hello, addr = wii.recvfrom(16)
            self.assertEqual(hello, b"WGHI")
            target = ("127.0.0.1", self.PC_PORT)
            sim = WiiSim()
            rng = random.Random(5)
            t0 = time.monotonic()
            tl = []
            t = 50
            for i in range(20):
                fret = [G, R, Y, B, O][i % 5]
                tl += [(t, fret), (t + 20, fret | DOWN), (t + 50, fret), (t + 90, 0)]
                t += 130
            i = 0
            while True:
                now = (time.monotonic() - t0) * 1000
                pkts = []
                while i < len(tl) and tl[i][0] <= now:
                    pkts += sim.set(tl[i][1], now)
                    i += 1
                pkts += sim.heartbeat(now)
                for _, p in pkts:          # copias saem juntas aqui; perda de 25%
                    if rng.random() >= 0.25:
                        wii.sendto(p, target)
                if i >= len(tl) and now > tl[-1][0] + 200:
                    break
                time.sleep(0.002)
            out, _ = proc.communicate(timeout=10)
            wii.settimeout(0.2)
            stats = []
            pings = 0
            try:
                while True:
                    d, _ = wii.recvfrom(64)
                    if d[:4] == b"WGST":
                        stats.append(struct.unpack(">III", d[4:16]))
                    elif d[:4] == b"WGPI":
                        pings += 1
            except socket.timeout:
                pass
        finally:
            wii.close()
            if proc.poll() is None:
                proc.kill()
        self.assertIn("Conectado ao Wii!", out)
        for k in "dfjkl":
            self.assertEqual(out.count(f"] {k} aperta"), 4, f"tecla {k}\n{out}")
            self.assertEqual(out.count(f"] {k} solta"), 4, f"tecla {k}\n{out}")
        self.assertIn("perdidos", out)
        self.assertTrue(stats, "o receptor nao mandou WGST")
        self.assertGreater(stats[-1][0], 0)
        self.assertGreater(pings, 0)
        self.assertIn("Sessao:", out)

    def test_port_in_use_message(self):
        blocker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        blocker.bind(("0.0.0.0", self.PC_PORT + 1))
        try:
            res = subprocess.run(
                [sys.executable, os.path.join(PC, "wiiguitar_receiver.py"), "127.0.0.1", "--dry-run",
                 "--port", str(self.PC_PORT + 1), "--duration", "1"],
                capture_output=True, text=True, encoding="utf-8", timeout=10)
        finally:
            blocker.close()
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("ja esta em uso", res.stderr + res.stdout)


if __name__ == "__main__":
    unittest.main()
