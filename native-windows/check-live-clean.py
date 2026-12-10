import math
import pathlib
import struct
import sys
import wave

root = pathlib.Path(sys.argv[1])
raw = next(root.glob('Live-cleanup-check*.wav'), None) or next(
    p for p in root.glob('*.wav') if p.name != 'Clean live snapshot.wav'
)
clean = next((root / 'Live cleanup recovery').glob('*.wav'))

def read_wav(path):
    with wave.open(str(path), 'rb') as wav:
        assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) == (1, 2, 48_000)
        return decode(wav.readframes(wav.getnframes()))

def decode(data):
    return struct.unpack('<' + str(len(data) // 2) + 'h', data)

x, y = read_wav(raw), read_wav(clean)
snap = read_wav(root / 'Clean live snapshot.wav')
mp3 = decode((root / 'Decoded MP3.pcm').read_bytes())
assert len(x) == len(y) == 96_000
assert x[:48_000] == y[:48_000], "Cleanup modified audio captured before it was enabled"
assert 42_000 < len(snap) < 49_000 and snap == y[:len(snap)]
assert abs(len(mp3) - len(x)) < 2400

def amplitude(pcm, hz, start=72_000):
    n = 20_000
    w = 2 * math.pi * hz / 48_000
    osc = complex(math.cos(w), -math.sin(w))
    phase, accum = 1 + 0j, 0j
    for sample in pcm[start:start+n]:
        accum += sample * phase
        phase *= osc
    return abs(accum) * 2 / n

# Ensure the main WAV keeps the original noise, while both the live file
# and decoded MP3 remove it and preserve the independent voice proxy.
assert amplitude(x, 1600) > 1000 and amplitude(x, 1740) > 700
for pcm in (y, mp3):
    assert 0.8 < amplitude(pcm, 1600, 12000) / amplitude(x, 1600, 12000) < 1.2
    assert amplitude(pcm, 1600) < amplitude(x, 1600) * 0.5
    assert amplitude(pcm, 1740) < amplitude(x, 1740) * 0.5
    assert 0.8 < amplitude(pcm, 420) / amplitude(x, 420) < 1.2
print('Live copy identical to cleaned stream; decoded MP3 uses cleaned audio; original WAV retains noise.')
