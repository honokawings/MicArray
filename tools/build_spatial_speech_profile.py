"""Build a fixed 48-channel streaming speech filter from two solo recordings.

Requires NumPy and SciPy. Capture each source separately with the same array
position, channel order, input level and room setup used for monitoring.
"""

import argparse
import binascii
import hashlib
import mmap
import os
from pathlib import Path
import struct
import tempfile
import zlib

for env_key in ("OPENBLAS_NUM_THREADS", "MKL_NUM_THREADS", "OMP_NUM_THREADS"):
    os.environ.setdefault(env_key, "2")

import numpy as np
from scipy import fft

SAMPLE_RATE = 48000
CHANNELS = 48
LAGS = (0, 1, 2, 4)
MAGIC = b"MSPF0001"
RAW_SCALE = 8388608
PACKET_BYTES = CHANNELS * 200 * 4
REVERSE = bytes(int(f"{value:08b}"[::-1], 2) for value in range(256))


def packet_crc(payload):
    crc = binascii.crc_hqx(payload.translate(REVERSE), 0xffff)
    return (REVERSE[crc >> 8] | (REVERSE[crc & 255] << 8)) ^ 0xffff


def decode_recording(source, destination):
    """Extract interleaved i32 samples from the audio packets of a MAV recording."""
    with source.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
        magic, rate, channels = struct.unpack_from("<8sII", data)
        version3 = magic in (b"MAVRAW03", b"MAVSIM03")
        if (not version3 and magic not in (b"MAVRAW01", b"MAVRAW02")) or (rate, channels) != (SAMPLE_RATE, CHANNELS):
            raise ValueError(f"{source.name}: expected a 48-channel, 48 kHz MAV recording")
        end = len(data) - 56
        index, _, signature, footer = struct.unpack_from("<qq32s8s", data, end)
        if footer != b"MAVEND01" or not 16 < index < end:
            raise ValueError(f"{source.name}: invalid MAV footer")
        entries = data[index:end]
        if hashlib.sha256(entries + data[end:end + 16]).digest() != signature:
            raise ValueError(f"{source.name}: invalid MAV index checksum")
        with destination.open("wb") as stream:
            for _, offset, size, kind, checksum in struct.iter_unpack("<qqIHH", entries):
                if kind == 3:
                    continue
                if kind not in (1, 2) and not (version3 and kind in (4, 5)):
                    raise ValueError(f"{source.name}: invalid audio encoding")
                if not 16 <= offset < offset + size <= index:
                    raise ValueError(f"{source.name}: invalid audio packet bounds")
                payload = data[offset:offset + size]
                if packet_crc(payload) != checksum:
                    raise ValueError(f"{source.name}: invalid audio packet checksum")
                if kind in (4, 5):
                    # Check the complete packet first. The profile uses only the raw array.
                    if len(payload) <= 400:
                        raise ValueError(f"{source.name}: incomplete external reference")
                    payload = payload[:-400]
                    kind -= 3
                if kind == 1:
                    if len(payload) <= 4 or struct.unpack_from(">I", payload)[0] != PACKET_BYTES:
                        raise ValueError(f"{source.name}: invalid compressed audio packet")
                    decoder = zlib.decompressobj()
                    planes = decoder.decompress(payload[4:], PACKET_BYTES + 1)
                    if not decoder.eof or len(planes) != PACKET_BYTES:
                        raise ValueError(f"{source.name}: invalid compressed audio payload")
                    payload = np.frombuffer(planes, dtype="u1").reshape(4, -1).T.tobytes()
                if len(payload) != PACKET_BYTES:
                    raise ValueError(f"{source.name}: invalid raw audio packet size")
                stream.write(payload)


def spectrogram(path, scratch, fft_size, bands):
    if path.suffix.lower() == ".mav":
        source = scratch.with_suffix(".i32")
        decode_recording(path, source)
    else:
        source = path
    if source.stat().st_size % (4 * CHANNELS):
        raise ValueError(f"{path.name}: expected interleaved raw 48-channel signed i32 samples")
    samples = np.memmap(source, mode="r", dtype="<i4").reshape(-1, CHANNELS)
    if len(samples) < SAMPLE_RATE:
        raise ValueError(f"{path.name}: expected a recording lasting at least one second")
    hop = fft_size // 4
    starts = np.arange(-fft_size + hop, len(samples), hop)
    window = np.sin(np.pi * np.arange(fft_size) / fft_size).astype("f")
    result = np.lib.format.open_memmap(
        scratch, mode="w+", dtype="F", shape=(len(bands), len(starts), CHANNELS)
    )
    for first in range(0, len(starts), 16):
        positions = starts[first:first + 16, None] + np.arange(fft_size)
        valid = (positions >= 0) & (positions < len(samples))
        chunks = samples[np.clip(positions, 0, len(samples) - 1)].astype("f") / RAW_SCALE
        chunks *= (window * valid)[:, :, None]
        result[:, first:first + len(positions)] = fft.rfft(chunks, axis=1)[:, bands].transpose(1, 0, 2)
    return result, len(samples)


def steer(frequencies, azimuth, elevation):
    azimuth, elevation = np.radians([azimuth, elevation])
    x = np.tile((np.arange(8) - 3.5) * .05, 6)
    y = np.repeat((2.5 - np.arange(6)) * .05, 8)
    delay = (x * np.sin(azimuth) * np.cos(elevation) + y * np.sin(elevation)) / 343
    return (np.exp(2j * np.pi * frequencies[:, None] * delay) / CHANNELS).astype("F")


def covariance(matrix):
    return matrix.swapaxes(1, 2).conj() @ matrix / matrix.shape[1]


def build_weights(recordings, frequencies, target, fraction, strength):
    rank = 6
    dimensions = CHANNELS + (len(LAGS) - 1) * rank
    eye = np.eye(dimensions)
    weights = np.zeros((len(LAGS), len(frequencies), CHANNELS), dtype="F")
    p_ref = np.zeros(len(frequencies), dtype="d")
    p_out = np.zeros_like(p_ref)
    for first in range(0, len(frequencies), 12):
        subset = slice(first, first + 12)
        speech = recordings["speech"][0][subset]
        noise = recordings["noise"][0][subset]
        frames = slice(max(LAGS) + 4, int(noise.shape[1] * fraction) - 5)
        _, basis = np.linalg.eigh(covariance(noise[:, frames]))
        basis = basis[:, :, -rank:]
        statistics = {}
        for name, (spectra, _) in recordings.items():
            block = spectra[subset]
            reduced = block @ basis
            number = block.shape[1]
            current = np.arange(max(LAGS) + 4, int(number * (1 if name == "mix" else fraction)) - 5)
            if len(current) < 12:
                raise ValueError("Calibration portion is too short for the selected frame size")
            stacked = np.concatenate(
                [block[:, current]] + [reduced[:, current - lag] for lag in LAGS[1:]], axis=2
            )
            statistics[name] = covariance(stacked)
            if name == "speech":
                ref = speech[:, current] @ target[subset, :, None]
                correlation = stacked.swapaxes(1, 2).conj() @ ref / len(current)
                p_ref[subset] = np.mean(abs(ref[:, :, 0]) ** 2, axis=1)
        speech_cov = statistics["speech"]
        noise_cov = statistics["noise"]
        if "mix" in statistics:
            noise_cov = .9 * noise_cov + .1 * statistics["mix"]
        power = (speech_cov + noise_cov).diagonal(axis1=1, axis2=2)[:, :CHANNELS].mean(axis=1).real
        system = speech_cov + strength * noise_cov + (.0007 * power + 1e-17)[:, None, None] * eye
        solution = np.linalg.solve(system, correlation).astype("F")
        weights[0, subset] = solution[:, :CHANNELS, 0]
        for i in range(1, len(LAGS)):
            column = CHANNELS + (i - 1) * rank
            weights[i, subset] = (basis @ solution[:, column:column + rank])[:, :, 0]
        p_out[subset] = (solution.swapaxes(1, 2).conj() @ speech_cov @ solution)[:, 0, 0].real
    return weights, p_ref, p_out


def equalize(frequencies, speech_power, output_power):
    centers = np.geomspace(120, 7200, 20)
    ratios = []
    for center in centers:
        band = (frequencies >= center / 1.35) & (frequencies <= center * 1.35)
        ratios.append(10 * np.log10(
            (speech_power[band].sum() + 1e-30) / (output_power[band].sum() + 1e-30)
        ))
    tilt = np.clip(.7 * (ratios - np.median(ratios)), -3.5, 3.5)
    edges = np.r_[0, 65, 95, centers, 8300, 9800, SAMPLE_RATE / 2]
    response = np.r_[0, 0, .67, 10 ** (tilt / 20), .75, 0, 0]
    return np.interp(frequencies, edges, response)


def render(spectra, length, weights, fft_size, bands):
    hop = fft_size // 4
    window = np.sin(np.pi * np.arange(fft_size) / fft_size).astype("f")
    starts = np.arange(-fft_size + hop, length, hop) + fft_size
    output = np.zeros(length + 2 * fft_size, dtype="f")
    frequency_output = np.zeros((64, fft_size // 2 + 1), dtype="F")
    for first in range(0, len(starts), len(frequency_output)):
        indices = np.arange(first, min(len(starts), first + len(frequency_output)))
        bins = np.zeros((len(bands), len(indices)), dtype="F")
        for lag, row in zip(LAGS, weights):
            current = indices[indices >= lag]
            bins[:, indices >= lag] += np.einsum("ftc,fc->ft", spectra[:, current - lag], row)
        frequency_output[:len(indices), bands] = bins.T
        blocks = fft.irfft(frequency_output[:len(indices)], axis=1) * window
        for start, block in zip(starts[indices], blocks):
            output[start:start + fft_size] += block
    return output[fft_size:fft_size + length] / 2


def write_profile(path, weights, fft_size, bands):
    all_bins = np.zeros((len(LAGS), fft_size // 2 + 1, CHANNELS), dtype="<c8")
    all_bins[:, bands] = weights
    if not np.isfinite(all_bins).all() or np.any(abs(all_bins) > 10000):
        raise ValueError("Calibration produced unstable or out-of-range coefficients")
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as scratch:
        try:
            header = struct.pack("<8s5I", MAGIC, SAMPLE_RATE, CHANNELS, fft_size, fft_size // 4, len(LAGS))
            scratch.write(header + struct.pack(f"<{len(LAGS)}I", *LAGS) + all_bins.tobytes())
            scratch.close()
            Path(scratch.name).replace(path)
        finally:
            Path(scratch.name).unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--speech", required=True, type=Path, help="Solo target speech MAV or i32")
    parser.add_argument("--noise", required=True, type=Path, help="Solo interference MAV or i32")
    parser.add_argument("--mix", type=Path, help="Optional mixed MAV or i32 for a small covariance update")
    parser.add_argument("--azimuth", type=float, required=True, help="Target array azimuth in degrees")
    parser.add_argument("--elevation", type=float, required=True, help="Target array elevation in degrees")
    parser.add_argument("--fft-size", type=int, choices=[2048, 4096, 8192], default=4096)
    parser.add_argument("--strength", type=float, default=1.5)
    parser.add_argument("--training-fraction", type=float, default=.70)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--preview-dir", type=Path, help="Store all processed unboosted f32 previews")
    args = parser.parse_args()
    if not 0 < args.strength <= 20 or not .5 <= args.training_fraction <= 1:
        parser.error("Expected strength in (0,20] and training fraction in [0.5,1]")
    if not -90 <= args.azimuth <= 90 or not -90 <= args.elevation <= 90:
        parser.error("Expected azimuth and elevation in [-90,90]")
    freq = fft.rfftfreq(args.fft_size, 1 / SAMPLE_RATE)
    bands = np.flatnonzero((freq >= 65) & (freq <= 9800))
    freq = freq[bands]
    paths = {"speech": args.speech, "noise": args.noise}
    if args.mix is not None:
        paths["mix"] = args.mix
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.preview_dir:
        args.preview_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, ignore_cleanup_errors=True) as scratch:
        recordings = {
            key: spectrogram(path, Path(scratch) / f"{key}.npy", args.fft_size, bands)
            for key, path in paths.items()
        }
        target = steer(freq, args.azimuth, args.elevation)
        weights, speech, filtered = build_weights(
            recordings, freq, target, args.training_fraction, args.strength
        )
        weights *= equalize(freq, speech, filtered)[None, :, None]
        speech_preview = render(*recordings["speech"], weights, args.fft_size, bands)
        # Leave 14 dB of peak headroom for speech louder than the calibration take.
        speech_peak = np.quantile(abs(speech_preview), .9999)
        if speech_peak < 1e-9:
            raise ValueError("Selected target recording has insufficient signal to calibrate")
        gain = np.clip(.20 / speech_peak, .01, 1000)
        write_profile(args.output, weights * gain, args.fft_size, bands)
        if args.preview_dir:
            speech_preview.tofile(args.preview_dir / "speech.f32")
            for name, (spectra, length) in recordings.items():
                if name != "speech":
                    render(spectra, length, weights, args.fft_size, bands).tofile(
                        args.preview_dir / f"{name}.f32"
                    )
            del spectra
            (args.preview_dir / "gain.txt").write_text(f"{gain}\n", encoding="utf-8")
        del recordings
    print(f"Saved {args.output} ({20*np.log10(gain):.1f} dB fixed gain)")


if __name__ == "__main__":
    main()
