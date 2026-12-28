#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Turns an original impulse response recording into the file we ship.

Usage: prepare_impulses.py input.wav output.wav

Removes silence before the sound, stops where the tail sinks into noise, fades the end, converts to 48 kHz and
normalises to -1 dBFS. Writes 24-bit stereo WAV. Compress it afterwards, for example with `flac --best`, or with
`afconvert -f flac -d flac` on macOS. Needs numpy.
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


def main(source, destination):
    x, rate = read_wav(source)
    assert x.shape[1] == 2, "expected stereo"
    x = resample(x - x.mean(axis=0), rate)
    envelope = np.abs(x).max(axis=1)
    start = max(0, int(np.argmax(envelope > envelope.max() * 0.03)) - 24)
    x = x[start:]

    window = RATE // 50
    blocks = x[:len(x) // window * window].reshape(-1, window, 2)
    power = (blocks**2).mean(axis=(1, 2))
    noise = np.median(power[-max(5, len(power) // 10):])
    above = np.nonzero(power > noise * 2.5)[0]
    end = min(len(x), (int(above[-1]) + 4) * window)
    x = x[:end]
    fade = min(len(x) // 4, RATE // 2)
    x[-fade:] *= (0.5 + 0.5 * np.cos(np.linspace(0, np.pi, fade)))[:, None]
    x *= 10 ** (-1 / 20) / np.abs(x).max()

    values = np.round(x.reshape(-1) * 8388607).astype("<i4")
    body = values.view(np.uint8).reshape(-1, 4)[:, :3].tobytes()
    header = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(body), b"WAVE", b"fmt ", 16, 1, 2, RATE, RATE * 6, 6, 24,
                         b"data", len(body))
    open(destination, "wb").write(header + body)
    print(f"{destination}: {len(x) / RATE:.2f} s")


if __name__ == "__main__":
    main(*sys.argv[1:3])
