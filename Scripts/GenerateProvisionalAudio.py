# 環境音・足音・水しぶき・打音を合成する。標準ライブラリだけで同じ WAV を再現できる。
# 使い方: python Scripts/GenerateProvisionalAudio.py [--out-dir 出力先]

import argparse
import math
from pathlib import Path
import random
import struct
import wave


SAMPLE_RATE = 44100


def make_rain():
    frame_count = 2 * SAMPLE_RATE
    rng = random.Random(729110)
    noise = [rng.uniform(-1.0, 1.0) for _ in range(frame_count)]
    high_coefficient = math.exp(-2.0 * math.pi * 400.0 / SAMPLE_RATE)
    low_coefficient = 1.0 - math.exp(-2.0 * math.pi * 4000.0 / SAMPLE_RATE)
    previous_input = noise[-1]
    high = 0.0
    low = 0.0
    filtered = []

    # 周期的な雑音を 2 周通し、状態が落ち着いた 2 周目を使う。
    for cycle in range(2):
        for value in noise:
            high = high_coefficient * (high + value - previous_input)
            previous_input = value
            low += low_coefficient * (high - low)
            if cycle == 1:
                filtered.append(low)

    rms = math.sqrt(math.fsum(value * value for value in filtered) / frame_count)
    peak = max(abs(value) for value in filtered)
    scale = min(10.0 ** (-12.0 / 20.0) / rms, 0.999 / peak)
    return [value * scale for value in filtered]


def make_footstep(seed, duration, frequency, decay, noise_level):
    rng = random.Random(seed)
    frame_count = round(duration * SAMPLE_RATE)
    attack_frames = round(0.006 * SAMPLE_RATE)
    release_frames = round(0.025 * SAMPLE_RATE)
    samples = []

    for index in range(frame_count):
        time = index / SAMPLE_RATE
        attack = min(index / attack_frames, 1.0)
        release = min((frame_count - 1 - index) / release_frames, 1.0)
        window = (0.5 - 0.5 * math.cos(math.pi * attack))
        window *= 0.5 - 0.5 * math.cos(math.pi * release)
        tone = 0.55 * math.sin(2.0 * math.pi * frequency * time) * math.exp(-decay * time)
        noise = noise_level * rng.uniform(-1.0, 1.0) * math.exp(-time / 0.012)
        samples.append((tone + noise) * window)
    return samples


def set_level(samples, target_rms=0.12):
    rms = math.sqrt(math.fsum(value * value for value in samples) / len(samples))
    peak = max(abs(value) for value in samples)
    scale = min(target_rms / rms, 0.9 / peak)
    return [value * scale for value in samples]


def band_noise(rng, count, low_hz, high_hz):
    noise = [rng.uniform(-1.0, 1.0) for _ in range(count)]
    high_pass = math.exp(-math.tau * low_hz / SAMPLE_RATE)
    low_pass = 1.0 - math.exp(-math.tau * high_hz / SAMPLE_RATE)
    previous = noise[-1]
    high = low = smooth = 0.0
    filtered = []

    # 同じ雑音を 2 周通す。高域を 2 段で落とし、風や土の音を柔らかくする。
    for cycle in range(2):
        for value in noise:
            high = high_pass * (high + value - previous)
            previous = value
            low += low_pass * (high - low)
            smooth += low_pass * (low - smooth)
            if cycle == 1:
                filtered.append(smooth)
    return filtered


def make_loop(seed, low_hz, high_hz, *, bursts=0, floor=1.0):
    rng = random.Random(seed)
    count = 2 * SAMPLE_RATE
    noise = band_noise(rng, count, low_hz, high_hz)
    # 周期の異なる揺れを重ね、どちらもループ内で整数回繰り返す。
    gain = [floor * (1.0 + 0.24 * math.sin(math.tau * i / count)
                     + 0.12 * math.sin(3 * math.tau * i / count)) for i in range(count)]

    # 雨粒や草擦れの短い音が末尾を越えたら先頭に回す。
    for _ in range(bursts):
        start = rng.randrange(count)
        length = round(rng.uniform(0.025, 0.16) * SAMPLE_RATE)
        level = rng.uniform(0.4, 1.0)
        for i in range(length):
            gain[(start + i) % count] += level * math.sin(math.pi * i / length) ** 2
    return set_level([value * g for value, g in zip(noise, gain)])


def make_splash(seed):
    rng = random.Random(seed)
    count = round(0.28 * SAMPLE_RATE)
    noise = band_noise(rng, count, 700, 6400)
    samples = []
    for i, value in enumerate(noise):
        t = i / SAMPLE_RATE
        release = min(1.0, (count - 1 - i) / (0.01 * SAMPLE_RATE))
        samples.append(value * (1.0 - math.exp(-180 * t)) * math.exp(-18 * t) * release)

    # 水滴ごとに鳴り始めをずらし、短い音の高さを上げながら減衰させる。
    for _ in range(16):
        start = round(rng.uniform(0.01, 0.19) * SAMPLE_RATE)
        hz = rng.uniform(480, 2400)
        for i in range(round(0.08 * SAMPLE_RATE)):
            t = i / SAMPLE_RATE
            phase = math.tau * hz * t * (1.0 + 4.0 * t)
            samples[start + i] += 0.08 * math.sin(phase) * math.exp(-90 * t)
    return set_level(samples)


# 長さ（秒）、基音（Hz）、基音の減衰率、雑音の上限（Hz）、雑音の強さと減衰率
CONTACTS = {
    "grass": (0.26, 90, 25, 4900, 1.6, 15),
    "dirt": (0.21, 105, 24, 850, 2.0, 30),
    "rock": (0.13, 230, 44, 8500, 1.5, 95),
    "default": (0.20, 120, 23, 3800, 0.8, 60),
    "light": (0.16, 320, 36, 7200, 1.2, 75),
    "heavy": (0.32, 72, 15, 1900, 2.0, 32),
}


def make_contact(seed, kind, wet=False):
    rng = random.Random(seed)
    duration, hz, decay, cutoff, level, noise_decay = CONTACTS[kind]
    hz *= rng.uniform(0.88, 1.12)
    decay *= rng.uniform(0.9, 1.1)
    attack = 0.001 if kind in ("rock", "light") else 0.006
    count = round(duration * SAMPLE_RATE)
    noise = band_noise(rng, count, 180, cutoff)
    water = make_splash(seed + 1000) if wet else []
    samples = []
    for i, value in enumerate(noise):
        t = i / SAMPLE_RATE
        phase = math.tau * hz * t
        tone = math.sin(phase) + 0.35 * math.sin(2.73 * phase) * math.exp(-40 * t)
        sample = tone * math.exp(-decay * t) + level * value * math.exp(-noise_decay * t)
        if i < len(water):
            sample += 1.6 * water[i]
        window = min(1.0, t / attack, (count - 1 - i) / (0.02 * SAMPLE_RATE))
        samples.append(sample * math.sin(0.5 * math.pi * window) ** 2)
    return set_level(samples)


def write_wave(path, samples):
    pcm = struct.pack(f"<{len(samples)}h", *(round(value * 32767.0) for value in samples))
    with wave.open(str(path), "wb") as output:
        output.setnchannels(1)
        output.setsampwidth(2)
        output.setframerate(SAMPLE_RATE)
        output.writeframes(pcm)
    return f"PROVISIONAL_AUDIO file={path.name} frames={len(samples)} bytes={path.stat().st_size}"


def main():
    parser = argparse.ArgumentParser(description="仮の環境音・足音・水しぶき・打音の WAV を生成します。")
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "Assets" / "Audio" / "Provisional",
        help="WAV の出力先",
    )
    args = parser.parse_args()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    sounds = [
        ("rain_loop.wav", make_rain()),
        ("footstep_01.wav", make_footstep(729111, 0.18, 95.0, 19.0, 0.28)),
        ("footstep_02.wav", make_footstep(729112, 0.20, 120.0, 23.0, 0.35)),
        ("footstep_03.wav", make_footstep(729113, 0.22, 150.0, 27.0, 0.31)),
        ("wind_loop.wav", make_loop(729120, 55, 340)),
        ("rain_light_loop.wav", make_loop(729121, 1400, 6500, bursts=48, floor=0.7)),
        ("rain_heavy_loop.wav", make_loop(729122, 220, 4600)),
        ("grass_rustle_loop.wav", make_loop(729123, 2400, 8200, bursts=15, floor=0.04)),
    ]
    for surface, seed in (("grass", 729130), ("dirt", 729140), ("rock", 729150), ("default", 729160)):
        for i in range(1, 4):
            if surface != "default":
                sounds.append((f"footstep_{surface}_dry_{i:02}.wav", make_contact(seed + i, surface)))
            sounds.append((f"footstep_{surface}_wet_{i:02}.wav", make_contact(seed + 3 + i, surface, wet=True)))
    for i in range(1, 4):
        sounds.append((f"splash_{i:02}.wav", make_splash(729170 + i)))
    for kind, seed in (("light", 729180), ("heavy", 729190)):
        for i in range(1, 3):
            sounds.append((f"impact_{kind}_{i:02}.wav", make_contact(seed + i, kind)))

    results = [write_wave(args.out_dir / name, samples) for name, samples in sounds]
    for result in results:
        print(result)


if __name__ == "__main__":
    main()
