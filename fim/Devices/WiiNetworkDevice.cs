using System.Buffers.Binary;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace FestivalInstrumentMapper.Devices
{
    /// <summary>
    /// Guitarra do Guitar Hero conectada num Wiimote, recebida pela rede do
    /// homebrew "WiiGuitar Link". O estado e convertido para o layout de uma
    /// guitarra Guitar Hero de Xbox 360 (XInput) e depois para GIP pelo
    /// conversor que ja existe (ToGip.XInput_GH).
    /// </summary>
    internal class WiiNetworkDevice : InstrumentMapperDevice
    {
        private const int Port = 4242;
        private const int PacketV1Size = 18;
        private const int PacketV2Size = 20;   // + contador de palhetadas e trastes da palhetada
        private const long StrumPulseMs = 30;  // palhetada recuperada fica apertada esse tempo
        private const int MaxRecover = 4;
        private const long HelloIntervalMs = 1000;
        private const long SignalTimeoutMs = 500;

        // bits do pacote do Wii (mesma ordem do main.c)
        private const int BitGreen = 0, BitRed = 1, BitYellow = 2, BitBlue = 3, BitOrange = 4,
            BitStrumUp = 5, BitStrumDown = 6, BitPlus = 7, BitMinus = 8,
            BitJoyLeft = 11, BitJoyRight = 12;

        private sealed class Settings
        {
            public string wii_ip { get; set; } = "";
            public int player { get; set; } = 1;
            public string tilt_axis { get; set; } = "pitch";
            public int tilt_threshold { get; set; } = 45;
        }

        private static string SettingsPath => Path.Combine(AppContext.BaseDirectory, "wii_network.json");

        private Settings _settings = LoadSettings();
        private UdpClient? _udp;
        private IPEndPoint? _wii;
        private readonly Stopwatch _clock = Stopwatch.StartNew();
        private long _lastHello = -HelloIntervalMs;
        private long _lastPacket = -SignalTimeoutMs;
        private uint? _lastSeq;
        private byte? _lastStrumCount;
        private long _pulseUntil = -1;
        private XInputButton _pulseButtons;
        private XInputGamepad _state = Neutral();

        private static Settings LoadSettings()
        {
            try
            {
                if (File.Exists(SettingsPath))
                    return JsonSerializer.Deserialize<Settings>(File.ReadAllText(SettingsPath)) ?? new Settings();
            }
            catch { }
            return new Settings();
        }

        private void SaveSettings()
        {
            File.WriteAllText(SettingsPath, JsonSerializer.Serialize(_settings, new JsonSerializerOptions { WriteIndented = true }));
        }

        public override bool Exists() => true;

        public override string ToString()
        {
            string ip = string.IsNullOrWhiteSpace(_settings.wii_ip) ? "IP ainda não definido" : _settings.wii_ip;
            return $"Guitarra do Wii pela rede ({ip})";
        }

        public override void Open()
        {
            _settings = LoadSettings();
            string answer = Microsoft.VisualBasic.Interaction.InputBox(
                "IP do Wii (aparece na TV no WiiGuitar Link):",
                "Guitarra do Wii pela rede",
                _settings.wii_ip);
            if (string.IsNullOrWhiteSpace(answer))
                throw new Exception("Nenhum IP do Wii informado.");
            answer = answer.Trim().Split(':')[0];   // aceita "192.168.0.50:4242"
            if (!IPAddress.TryParse(answer, out var ip))
                throw new Exception($"IP inválido: {answer}");

            _settings.wii_ip = ip.ToString();
            SaveSettings();

            _wii = new IPEndPoint(ip, Port);
            _udp = new UdpClient(new IPEndPoint(IPAddress.Any, 4243)); // o Wii envia para a porta 4243
            _udp.Client.ReceiveTimeout = 10;
            // Windows: ignora o "ICMP porta inalcançável" quando o Wii ainda não abriu o app
            const int SIO_UDP_CONNRESET = -1744830452;
            _udp.Client.IOControl(SIO_UDP_CONNRESET, new byte[] { 0 }, null);

            _lastHello = -HelloIntervalMs;
            _lastPacket = -SignalTimeoutMs;
            _lastSeq = null;
            _lastStrumCount = null;
            _pulseUntil = -1;
            _state = Neutral();
        }

        public override void Close()
        {
            _udp?.Dispose();
            _udp = null;
        }

        protected override void DisposeManaged() => Close();

        public override ToGipAction GetGipConverter() => ToGip.XInput_GH;

        public override int GetReadLength() => Marshal.SizeOf<XInputGamepad>();

        public override void Read(Span<byte> buffer)
        {
            if (_udp == null || _wii == null)
                throw new Exception("Dispositivo do Wii não foi aberto.");

            long now = _clock.ElapsedMilliseconds;
            if (now - _lastHello >= HelloIntervalMs)
            {
                _udp.Send(Encoding.ASCII.GetBytes("WGHI"), 4, _wii);
                _lastHello = now;
            }

            try
            {
                // le todos os pacotes que chegaram (senao a fila atrasa o jogo)
                do
                {
                    IPEndPoint? from = null;
                    byte[] data = _udp.Receive(ref from);
                    if (TryDecode(data, out var gamepad))
                    {
                        _state = gamepad;
                        _lastPacket = _clock.ElapsedMilliseconds;
                    }
                } while (_udp.Available > 0);
            }
            catch (SocketException ex) when (ex.SocketErrorCode is SocketError.TimedOut or SocketError.ConnectionReset)
            {
                // sem pacote agora: repete o último estado
            }

            if (_clock.ElapsedMilliseconds - _lastPacket > SignalTimeoutMs)
            {
                _state = Neutral();   // sem sinal: solta tudo
                _lastSeq = null;
                _lastStrumCount = null;
                _pulseUntil = -1;
            }

            XInputGamepad output = _state;
            if (_clock.ElapsedMilliseconds < _pulseUntil)
                output.Buttons |= _pulseButtons;   // palhetada cujo pacote se perdeu na rede
            MemoryMarshal.Write(buffer, in output);
        }

        private static XInputGamepad Neutral() => new() { RightThumbX = short.MinValue };

        private bool TryDecode(byte[] p, out XInputGamepad gp)
        {
            gp = Neutral();
            if ((p.Length != PacketV1Size && p.Length != PacketV2Size) || p[0] != 'W' || p[1] != 'G' || p[2] != 'T' || p[3] != 'R')
                return false;
            if (p[5] != _settings.player - 1)
                return false;

            uint seq = BinaryPrimitives.ReadUInt32BigEndian(p.AsSpan(14));
            if (_lastSeq is uint last && (seq == last || ((seq - last) & 0x80000000) != 0))
                return false;   // pacote velho ou repetido
            _lastSeq = seq;

            if ((p[9] & 1) == 0)
                return true;    // Wiimote sem guitarra: estado neutro

            ushort b = BinaryPrimitives.ReadUInt16BigEndian(p.AsSpan(6));
            bool Has(int bit) => (b & (1 << bit)) != 0;

            XInputButton buttons = 0;
            if (Has(BitGreen)) buttons |= XInputButton.A;
            if (Has(BitRed)) buttons |= XInputButton.B;
            if (Has(BitYellow)) buttons |= XInputButton.Y;
            if (Has(BitBlue)) buttons |= XInputButton.X;
            if (Has(BitOrange)) buttons |= XInputButton.LeftShoulder;
            if (Has(BitStrumUp)) buttons |= XInputButton.DpadUp;
            if (Has(BitStrumDown)) buttons |= XInputButton.DpadDown;
            if (Has(BitPlus)) buttons |= XInputButton.Start;
            if (Has(BitMinus)) buttons |= XInputButton.Back;
            if (Has(BitJoyLeft)) buttons |= XInputButton.DpadLeft;
            if (Has(BitJoyRight)) buttons |= XInputButton.DpadRight;
            gp.Buttons = buttons;

            // Wii novo (v2): conta as palhetadas; se alguma se perdeu, aperta a palheta rapidinho
            if (p.Length >= PacketV2Size && p[4] >= 2)
            {
                byte count = p[18], info = p[19];
                bool strumHeld = Has(BitStrumUp) || Has(BitStrumDown);
                if (_lastStrumCount is byte lastCount)
                {
                    int n = (byte)(count - lastCount);
                    if (n > 0 && n <= MaxRecover && !strumHeld)
                    {
                        XInputButton pulse = (info & 0x80) != 0 ? XInputButton.DpadUp : XInputButton.DpadDown;
                        if ((info & 1) != 0) pulse |= XInputButton.A;
                        if ((info & 2) != 0) pulse |= XInputButton.B;
                        if ((info & 4) != 0) pulse |= XInputButton.Y;
                        if ((info & 8) != 0) pulse |= XInputButton.X;
                        if ((info & 16) != 0) pulse |= XInputButton.LeftShoulder;
                        _pulseButtons = pulse;
                        _pulseUntil = _clock.ElapsedMilliseconds + StrumPulseMs;
                    }
                }
                _lastStrumCount = count;
            }

            // whammy: -32768 solto ... 32767 apertado
            gp.RightThumbX = (short)(p[8] * 65535 / 255 - 32768);

            // inclinação: positivo = braço da guitarra para cima
            short pitch = BinaryPrimitives.ReadInt16BigEndian(p.AsSpan(10));
            short roll = BinaryPrimitives.ReadInt16BigEndian(p.AsSpan(12));
            bool tilted;
            if ((p[9] & 4) != 0)
            {
                // Wii calibrado (1 + 2 no Wiimote): ele mesmo diz se esta inclinada
                tilted = (p[9] & 2) != 0;
            }
            else
            {
                int value = _settings.tilt_axis == "roll" ? roll : pitch;
                int th = _settings.tilt_threshold;
                tilted = th >= 0 ? value >= th : value <= th;
            }
            gp.RightThumbY = tilted ? short.MaxValue : (short)0;

            return true;
        }
    }
}
