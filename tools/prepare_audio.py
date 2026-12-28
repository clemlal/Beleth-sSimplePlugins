#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Turns an original recording into the file we ship. Needs numpy.

Usage: prepare_audio.py impulse input.wav output.wav
       prepare_audio.py note input.wav output.wav SECONDS

impulse: for resources/ir. Removes silence before the sound, stops where the tail sinks into noise, fades the end,
         converts to 48 kHz and writes 24 bits.
note:    for resources/samples. Removes silence before the sound, keeps the given length, fades the end, keeps the
         sample rate and writes 16 bits with dither.

Both normalise to -1 dBFS and write stereo WAV. Compress it afterwards, for example with `flac --best`, or with
`afconvert -f flac -d flac` on macOS.
"""
import struct
import sys

import numpy as np

RATE = 48000


def read_wav(path):
    data = open(path, "rb").read()
    assert data[:4] == b"RIFF" and data[8:12] == b"WAVE", "not a WAV file"
    position, fmt, audio = 12, None, None
    while position + 8 <= len(data):
        name, size = data[position:position + 4], struct.unpack("<I", data[position + 4:position + 8])[0]
        body = data[position + 8:position + 8 + size]
        if name == b"fmt ":
            fmt = body
        elif name == b"data":
            audio = body
        position += 8 + size + (size & 1)
    code, channels, rate, _, _, bits = struct.unpack("<HHIIHH", fmt[:16])
    if code == 0xFFFE:
        code = struct.unpack("<H", fmt[24:26])[0]
    if code == 3 and bits == 32:
        x = np.frombuffer(audio, "<f4").astype(float)
    elif code == 1 and bits == 16:
        x = np.frombuffer(audio, "<i2") / 32768.0
    elif code == 1 and bits == 24:
        raw = np.frombuffer(audio[:len(audio) // 3 * 3], np.uint8).reshape(-1, 3).astype(np.int32)
        x = (((raw[:, 0] | raw[:, 1] << 8 | raw[:, 2] << 16) ^ 0x800000) - 0x800000) / 8388608.0
    else:
        raise ValueError(f"unsupported format {code}/{bits}")
    return x[:len(x) // channels * channels].reshape(-1, channels), rate


def resample(x, rate):
    if rate == RATE:
        return x
    length = int(round(len(x) * RATE / rate))
    spectrum = np.fft.rfft(np.vstack([x, np.zeros_like(x)]), axis=0)
    bins = length + 1
    out = np.zeros((bins, x.shape[1]), complex)
    n = min(bins, len(spectrum))
    out[:n] = spectrum[:n]
    return np.fft.irfft(out, 2 * length, axis=0)[:length] * RATE / rate


def write_wav(path, x, rate, bits):
    size = bits // 8
    values = np.round(x.reshape(-1) * (2 ** (bits - 1) - 1)).astype("<i4")
    body = values.view(np.uint8).reshape(-1, 4)[:, :size].tobytes()
    header = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(body), b"WAVE", b"fmt ", 16, 1, 2, rate,
                         rate * 2 * size, 2 * size, bits, b"data", len(body))
    open(path, "wb").write(header + body)
    print(f"{path}: {len(x) / rate:.2f} s")


def fade_out(x, frames):
    x[-frames:] *= (0.5 + 0.5 * np.cos(np.linspace(0, np.pi, frames)))[:, None]


def cut_start(x, threshold, keep):
    envelope = np.abs(x).max(axis=1)
    return x[max(0, int(np.argmax(envelope > envelope.max() * threshold)) - keep):]


def normalised(x):
    return x * 10 ** (-1 / 20) / np.abs(x).max()


def impulse(x, rate):
    x = cut_start(resample(x, rate), 0.03, 24)
    window = RATE // 50
    blocks = x[:len(x) // window * window].reshape(-1, window, 2)
    power = (blocks**2).mean(axis=(1, 2))
    noise = np.median(power[-max(5, len(power) // 10):])
    above = np.nonzero(power > noise * 2.5)[0]
    x = x[:min(len(x), (int(above[-1]) + 4) * window)]
    fade_out(x, min(len(x) // 4, RATE // 2))
    return normalised(x), RATE, 24


def note(x, rate, seconds):
    x = cut_start(x, 0.01, rate // 500)[:int(seconds * rate)]
    x[:rate // 1000] *= np.linspace(0, 1, rate // 1000)[:, None]
    fade_out(x, len(x) // 8)
    random = np.random.default_rng(1)
    dither = (random.random(x.shape) - random.random(x.shape)) / 32768
    return normalised(x) + dither, rate, 16


def main(job, source, destination, *more):
    x, rate = read_wav(source)
    assert x.shape[1] == 2, "expected stereo"
    x = x - x.mean(axis=0)
    write_wav(destination, *(impulse(x, rate) if job == "impulse" else note(x, rate, float(more[0]))))


if __name__ == "__main__":
    main(*sys.argv[1:])
