# Gera timbres de teste (sintetizados, livres de direitos)
import math, os, struct, wave
R = 44100
def wav(path, freq, secs, fn):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(R)
        w.writeframes(b"".join(struct.pack("<h", int(12000 * fn(freq, i / R))) for i in range(int(R * secs))))
def piano(f, t):
    return sum(math.sin(2*math.pi*f*h*t) / h**1.6 * math.exp(-t*(0.8+h*0.6)) for h in range(1, 8)) * min(1, t*400) * 0.8
def pad(f, t):
    return sum(math.sin(2*math.pi*f*h*t) / h**1.8 for h in range(1, 7)) * 0.6
for cat, name, fn, secs, loop in [("Piano", "Piano Demo", piano, 3.0, False), ("Pads", "Pad Demo", pad, 2.0, True)]:
    lines = []
    for root, lo, hi in [(36, 0, 41), (48, 42, 53), (60, 54, 65), (72, 66, 77), (84, 78, 127)]:
        f = 440 * 2 ** ((root - 69) / 12)
        if loop: f = round(f)  # ciclos inteiros em 1 s: loop sem estalo
        file = f"amostras/{root}.wav"
        wav(f"Timbres/{cat}/{name}/{file}", f, secs, fn)
        extra = f" loop_mode=loop_continuous loop_start={R//2} loop_end={R//2+R-1}" if loop else ""
        lines.append(f"<region> sample={file} lokey={lo} hikey={hi} pitch_keycenter={root}{extra}")
        if loop: lines[-1] += f" tune={round(1200*math.log2(440*2**((root-69)/12)/f))}"
    open(f"Timbres/{cat}/{name}/{name}.sfz", "w").write("\n".join(lines) + "\n")
