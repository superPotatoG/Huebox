"""Huebox sound effects: every cue synthesised from scratch (own work - no samples, no third-party recordings).

Palette: a shadow-puppet theatre band (Chinese opera percussion and a plucked string).
  wood   - woodblock (bangzi) and clapper (ban): building, menus, run start / reset
  string - plucked string (Karplus-Strong, pipa-like): the colours. Every primary slot is one note of an A-major
           triad - R = A4, G = C#5, B = E5 - so a colour sounds like the light it is made of: C[-GB] plays C#5 + E5,
           W[RGB] the whole chord, and mixing light is adding notes.
  metal  - small gong (xiaoluo, pitch rises), big gong (daluo, pitch falls), small cymbal (xiaobo): stage events
  stone  - stone chime (qing): an objective done

Usage (bundled UE Python or any Python 3, standard library only):
  python -I Scripts/audio/gen_sfx.py [--out DIR] [--report] [--only NAME ...]
Writes 16-bit mono 44.1 kHz WAVs SFX_<Cue>.wav and SFX_Color_<X>.wav (default: Scripts/audio/wav), then
Scripts/import_audio.py imports them as /Game/Huebox/Audio/SFX_* (the names UHueAudioSubsystem loads).
Deterministic: fixed seeds, so the same script always writes the same files.
"""

import argparse
import array
import math
import os
import random
import struct
import sys
import wave

SR = 44100
TWO_PI = 2.0 * math.pi


# ---- Buffers ------------------------------------------------------------------------------------------------------

def buf(seconds):
    return array.array('d', bytes(8 * int(seconds * SR)))


def mix_into(dst, src, start_seconds=0.0, gain=1.0):
    """Adds src into dst at start_seconds (dst grows if needed). Returns dst."""
    offset = int(round(start_seconds * SR))
    need = offset + len(src)
    if need > len(dst):
        dst.extend(array.array('d', bytes(8 * (need - len(dst)))))
    for i in range(len(src)):
        dst[offset + i] += src[i] * gain
    return dst


def scaled(src, gain):
    out = array.array('d', src)
    for i in range(len(out)):
        out[i] *= gain
    return out


# ---- Filters ------------------------------------------------------------------------------------------------------

def biquad(x, kind, fc, q=0.707):
    """RBJ cookbook biquad (lowpass / highpass / bandpass with 0 dB peak). Returns a new array."""
    fc = min(fc, 0.45 * SR)
    w0 = TWO_PI * fc / SR
    cw, sw = math.cos(w0), math.sin(w0)
    alpha = sw / (2.0 * q)
    if kind == 'lp':
        b0, b1, b2 = (1 - cw) / 2, 1 - cw, (1 - cw) / 2
    elif kind == 'hp':
        b0, b1, b2 = (1 + cw) / 2, -(1 + cw), (1 + cw) / 2
    elif kind == 'bp':
        b0, b1, b2 = alpha, 0.0, -alpha
    else:
        raise ValueError(kind)
    a0, a1, a2 = 1 + alpha, -2 * cw, 1 - alpha
    b0, b1, b2, a1, a2 = b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0
    out = array.array('d', bytes(8 * len(x)))
    x1 = x2 = y1 = y2 = 0.0
    for i in range(len(x)):
        x0 = x[i]
        y0 = b0 * x0 + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        out[i] = y0
        x2, x1, y2, y1 = x1, x0, y1, y0
    return out


def dc_block(x, fc=20.0):
    """One-pole high-pass: removes DC drift so a cue never starts or ends offset."""
    r = math.exp(-TWO_PI * fc / SR)
    out = array.array('d', bytes(8 * len(x)))
    prev_x = prev_y = 0.0
    for i in range(len(x)):
        y = x[i] - prev_x + r * prev_y
        out[i] = y
        prev_x, prev_y = x[i], y
    return out


# ---- Sources ------------------------------------------------------------------------------------------------------

def noise(seconds, seed):
    rng = random.Random(seed)
    out = buf(seconds)
    for i in range(len(out)):
        out[i] = rng.uniform(-1.0, 1.0)
    return out


def envelope_exp(x, tau, attack=0.002):
    """Linear attack (no click), then exponential decay with time constant tau (seconds)."""
    n_attack = max(1, int(attack * SR))
    k = math.exp(-1.0 / (tau * SR))
    level = 1.0
    for i in range(len(x)):
        a = i / n_attack if i < n_attack else 1.0
        x[i] *= a * level
        if i >= n_attack:
            level *= k
    return x


def damped_partials(partials, seconds, glide=None, attack=0.002, seed=0):
    """
    Sum of damped sinusoids (modal synthesis). partials: (frequency Hz, amplitude, decay tau s, detune Hz). A
    detune adds a twin partial that far apart, which beats like a real gong or bell. glide(t) multiplies every
    frequency at time t (pitch bend). Random start phases (seeded) keep twins from cancelling at t = 0.
    """
    n = int(seconds * SR)
    out = array.array('d', bytes(8 * n))
    rng = random.Random(seed)
    multipliers = None
    if glide is not None:
        multipliers = array.array('d', (glide(i / SR) for i in range(n)))
    n_attack = max(1, int(attack * SR))
    for frequency, amplitude, tau, detune in partials:
        for f, amp in ((frequency, amplitude), (frequency + detune, amplitude * 0.6)) if detune else ((frequency, amplitude),):
            if f >= 0.45 * SR:
                continue
            phase = rng.uniform(0.0, TWO_PI)
            step = TWO_PI * f / SR
            k = math.exp(-1.0 / (tau * SR))
            level = amp
            for i in range(n):
                a = i / n_attack if i < n_attack else 1.0
                out[i] += a * level * math.sin(phase)
                phase += step * (multipliers[i] if multipliers is not None else 1.0)
                level *= k
                if level < 1e-5:
                    break
    return out


def pluck(frequency, seconds, brightness=0.55, sustain=0.996, pick=0.18, seed=1):
    """
    Karplus-Strong plucked string, tuned with a first-order all-pass for the fractional part of the period.
    brightness: one-pole low-pass on the noise burst (1 = bright); sustain: loop gain per period (closer to 1 = longer
    ring); pick: plucking position as a fraction of the string (a comb that shapes the timbre).
    """
    n = int(seconds * SR)
    period = SR / frequency
    # Loop delay = N (ring) + 0.5 (two-point average) + d (all-pass); keep d in [0.1, 1.1) for a flat delay.
    length = int(period - 0.5 - 0.1)
    d = period - 0.5 - length
    c = (1.0 - d) / (1.0 + d)
    rng = random.Random(seed)
    excitation = [rng.uniform(-1.0, 1.0) for _ in range(length)]
    lp = 0.0
    for i in range(length):
        lp += brightness * (excitation[i] - lp)
        excitation[i] = lp
    p = max(1, int(pick * length))
    ring = [excitation[i] - (excitation[i - p] if i >= p else 0.0) for i in range(length)]
    mean = sum(ring) / length
    ring = [v - mean for v in ring]

    out = array.array('d', bytes(8 * n))
    idx = 0
    last = 0.0
    ap_x1 = ap_y1 = 0.0
    for i in range(n):
        x = ring[idx]
        out[i] = x
        avg = sustain * 0.5 * (x + last)
        last = x
        y = c * avg + ap_x1 - c * ap_y1
        ap_x1, ap_y1 = avg, y
        ring[idx] = y
        idx += 1
        if idx == length:
            idx = 0
    return out


# ---- Instruments --------------------------------------------------------------------------------------------------

def woodblock(f0, seconds=0.25, tau=0.045, click=0.35, seed=11):
    """Hollow woodblock (bangzi): two inharmonic wood modes and a short knock of filtered noise."""
    body = damped_partials([(f0, 1.0, tau, 0.0), (f0 * 2.32, 0.35, tau * 0.55, 0.0), (f0 * 3.91, 0.12, tau * 0.35, 0.0)],
                           seconds, attack=0.0008, seed=seed)
    knock = envelope_exp(noise(0.02, seed + 1), 0.0025, attack=0.0003)
    knock = biquad(knock, 'bp', min(4.0 * f0, 6000.0), 1.4)
    return mix_into(body, knock, 0.0, click * 3.0)


def clapper(seconds=0.3, seed=21):
    """Clapper (ban): two hard boards slapped together - a bright crack over a short wooden ring."""
    crack = envelope_exp(noise(0.06, seed), 0.009, attack=0.0002)
    crack = biquad(crack, 'bp', 2300.0, 1.1)
    out = scaled(crack, 3.2)
    return mix_into(out, woodblock(930.0, seconds, tau=0.028, click=0.2, seed=seed + 5), 0.0, 0.6)


GONG_RATIOS = (1.0, 1.47, 1.93, 2.39, 2.87, 3.41, 3.96, 4.62)
GONG_AMPS = (1.0, 0.62, 0.45, 0.33, 0.24, 0.16, 0.11, 0.07)


def gong(f0, seconds, bend, bend_tau=0.12, decay=0.42, shimmer=0.12, damped=False, seed=31):
    """
    Flat Chinese gong: inharmonic partials with beating twins, a pitch bend right after the strike (small gong: up,
    bend > 1; big gong: down, bend < 1) and a little noise shimmer on the attack. damped: hand on the gong (short).
    """
    partials = []
    for k, (ratio, amp) in enumerate(zip(GONG_RATIOS, GONG_AMPS)):
        tau = seconds * decay / (1.0 + 0.55 * k)
        if damped:
            tau *= 0.35
        partials.append((f0 * ratio, amp, tau, 0.4 + 0.35 * k))

    def glide(t):
        return 1.0 + (bend - 1.0) * (1.0 - math.exp(-t / bend_tau))

    out = damped_partials(partials, seconds, glide=glide, attack=0.003, seed=seed)
    if shimmer > 0.0:
        hiss = envelope_exp(noise(min(seconds, 0.6), seed + 3), 0.09, attack=0.001)
        hiss = biquad(hiss, 'bp', 3200.0, 0.9)
        mix_into(out, hiss, 0.0, shimmer * 4.0)
    if damped:
        out = biquad(out, 'lp', 1400.0, 0.7)
    return out


def cymbal(seconds=0.7, tau=0.2, seed=41):
    """Small cymbal (xiaobo) 'chi': bright noise bands over a cluster of metallic partials."""
    hiss = envelope_exp(noise(seconds, seed), tau, attack=0.0008)
    high = biquad(hiss, 'hp', 4200.0, 0.7)
    band = biquad(hiss, 'bp', 7400.0, 1.2)
    metal = damped_partials([(3150.0, 0.30, tau * 1.3, 2.1), (4410.0, 0.25, tau * 1.1, 2.7), (5330.0, 0.22, tau, 3.2),
                             (6720.0, 0.18, tau * 0.9, 3.9), (8190.0, 0.12, tau * 0.8, 4.4)], seconds, attack=0.0008, seed=seed + 1)
    out = scaled(high, 0.9)
    mix_into(out, band, 0.0, 1.4)
    return mix_into(out, metal, 0.0, 0.7)


def chime(f0, seconds=1.8, seed=51):
    """Stone chime (qing): a clear struck stone with a few high, short partials."""
    return damped_partials([(f0, 1.0, seconds * 0.5, 0.9), (f0 * 2.76, 0.42, seconds * 0.24, 1.3),
                            (f0 * 5.40, 0.18, seconds * 0.12, 2.0), (f0 * 8.93, 0.07, seconds * 0.06, 0.0)],
                           seconds, attack=0.0015, seed=seed)


def thud(seconds=0.4, f_start=115.0, f_end=46.0, tau=0.11, seed=61):
    """Body hitting the stage floor: a falling low sine and dull noise."""
    n = int(seconds * SR)
    out = array.array('d', bytes(8 * n))
    phase = 0.0
    k = math.exp(-1.0 / (tau * SR))
    level = 1.0
    for i in range(n):
        t = i / SR
        f = f_end + (f_start - f_end) * math.exp(-t / 0.05)
        a = min(1.0, i / (0.002 * SR))
        out[i] = a * level * math.sin(phase)
        phase += TWO_PI * f / SR
        level *= k
    dull = biquad(envelope_exp(noise(min(seconds, 0.2), seed), 0.03, attack=0.0005), 'lp', 380.0, 0.8)
    return mix_into(out, dull, 0.0, 1.5)


def crack(seconds=0.8, center=2600.0, tinkles=0, seed=71):
    """Something brittle breaking: a noise snap, splintering wood modes and (glass) random high tinkles."""
    snap = biquad(envelope_exp(noise(0.25, seed), 0.035, attack=0.0002), 'bp', center, 0.8)
    out = scaled(snap, 3.0)
    splinters = damped_partials([(center * 0.27, 0.5, 0.05, 3.0), (center * 0.63, 0.35, 0.035, 5.0)], 0.3, attack=0.0005, seed=seed + 1)
    mix_into(out, splinters, 0.0, 1.0)
    rng = random.Random(seed + 2)
    for _ in range(tinkles):
        start = rng.uniform(0.01, seconds * 0.55)
        f = rng.uniform(2800.0, 7200.0)
        ping = damped_partials([(f, 1.0, rng.uniform(0.04, 0.16), 0.0), (f * 2.41, 0.3, 0.03, 0.0)], 0.3, attack=0.0004, seed=seed + 3)
        mix_into(out, ping, start, rng.uniform(0.12, 0.35))
    if len(out) < int(seconds * SR):
        mix_into(out, buf(seconds), 0.0, 0.0)
    return out


# ---- Colours: one note per primary slot --------------------------------------------------------------------------

# A-major triad: R = A4, G = C#5, B = E5 (equal temperament).
SLOT_NOTES = {'R': 440.0, 'G': 554.365, 'B': 659.255}
# The game's colours (labels as the player sees them) and the primary slots they hold.
COLORS = {
    'R': 'R',      # red      (enum A)
    'C': 'GB',     # cyan     (enum B)
    'W': 'RGB',    # white    (enum N)
    'G': 'G',      # green    (enum G)
    'Y': 'RG',     # yellow   (enum Y)
    'M': 'RB',     # magenta  (enum M)
    'B': 'B',      # blue     (enum V)
}


def color_chord(slots, seconds=1.6, strum=0.022):
    out = buf(seconds)
    for k, slot in enumerate(sorted(slots, key=lambda s: SLOT_NOTES[s])):
        note = pluck(SLOT_NOTES[slot], seconds - k * strum, brightness=0.6, sustain=0.9965, pick=0.17, seed=101 + k)
        mix_into(out, note, k * strum, 1.0)
    # The string's body: a gentle low-mid warmth, no harsh top.
    return biquad(out, 'lp', 5200.0, 0.6)


# ---- Cues ---------------------------------------------------------------------------------------------------------

def cue_ui_move():
    return woodblock(1520.0, 0.12, tau=0.018, click=0.25, seed=201)


def cue_ui_confirm():
    return clapper(0.3, seed=202)


def cue_ui_back():
    out = woodblock(820.0, 0.2, tau=0.03, seed=203)
    return mix_into(out, woodblock(610.0, 0.2, tau=0.03, seed=204), 0.065, 0.8)


def cue_place():
    out = woodblock(690.0, 0.28, tau=0.05, click=0.4, seed=205)
    return mix_into(out, thud(0.12, 160.0, 90.0, tau=0.03, seed=206), 0.0, 0.35)


def cue_collect():
    out = woodblock(1080.0, 0.2, tau=0.028, seed=207)
    return mix_into(out, woodblock(1420.0, 0.2, tau=0.028, seed=208), 0.045, 0.85)


def cue_rotate():
    return woodblock(1850.0, 0.08, tau=0.011, click=0.2, seed=209)


def cue_delay_tick():
    return woodblock(2450.0, 0.06, tau=0.007, click=0.3, seed=210)


def cue_denied():
    out = woodblock(330.0, 0.22, tau=0.035, click=0.15, seed=211)
    return biquad(out, 'lp', 1200.0, 0.7)


def cue_run_start():
    out = clapper(0.3, seed=212)
    return mix_into(out, gong(560.0, 1.4, bend=1.14, bend_tau=0.08, decay=0.4, shimmer=0.15, seed=213), 0.1, 0.75)


def cue_run_reset():
    out = buf(0.4)
    for k, (f, start) in enumerate(((900.0, 0.0), (660.0, 0.07), (480.0, 0.14))):
        mix_into(out, woodblock(f, 0.22, tau=0.03, click=0.25, seed=214 + k), start, 1.0 - 0.15 * k)
    return out


def cue_blocked():
    out = woodblock(430.0, 0.12, tau=0.018, click=0.1, seed=217)
    return biquad(out, 'lp', 900.0, 0.7)


def cue_key_move():
    out = cymbal(0.6, tau=0.14, seed=218)
    return mix_into(out, woodblock(1150.0, 0.15, tau=0.02, seed=219), 0.0, 0.5)


def cue_glass_break():
    out = crack(1.1, center=3100.0, tinkles=14, seed=220)
    return mix_into(out, cymbal(0.9, tau=0.22, seed=221), 0.0, 0.45)


def cue_crash():
    out = gong(165.0, 2.6, bend=0.86, bend_tau=0.35, decay=0.45, shimmer=0.1, seed=222)
    return mix_into(out, thud(0.5, seed=223), 0.0, 0.9)


def cue_brick_break():
    out = crack(0.5, center=1150.0, tinkles=0, seed=224)
    return mix_into(out, thud(0.25, 150.0, 70.0, tau=0.05, seed=225), 0.0, 0.6)


def cue_objective():
    return chime(1046.5, 1.6, seed=226)


def cue_board_complete():
    out = buf(2.6)
    # Accelerating woodblock roll (the drummer's cue), then gong and cymbal together.
    for k, start in enumerate((0.0, 0.16, 0.28, 0.37, 0.44, 0.5)):
        mix_into(out, woodblock(1000.0 if k % 2 == 0 else 1180.0, 0.2, tau=0.025, seed=227 + k), start, 0.55 + 0.07 * k)
    mix_into(out, gong(600.0, 1.9, bend=1.12, bend_tau=0.07, decay=0.42, shimmer=0.15, seed=240), 0.6, 0.85)
    return mix_into(out, cymbal(1.2, tau=0.3, seed=241), 0.6, 0.55)


def cue_run_failed():
    out = gong(230.0, 1.0, bend=0.88, bend_tau=0.15, decay=0.5, shimmer=0.0, damped=True, seed=242)
    return mix_into(out, gong(178.0, 1.1, bend=0.88, bend_tau=0.15, decay=0.5, shimmer=0.0, damped=True, seed=243), 0.28, 0.9)


def cue_level_complete():
    out = clapper(0.3, seed=244)
    mix_into(out, gong(150.0, 3.4, bend=0.88, bend_tau=0.4, decay=0.45, shimmer=0.12, seed=245), 0.08, 1.0)
    mix_into(out, cymbal(1.6, tau=0.4, seed=246), 0.08, 0.5)
    for k, f in enumerate((880.0, 1108.73, 1318.51)):
        mix_into(out, chime(f, 2.4, seed=247 + k), 0.6 + 0.05 * k, 0.32)
    return out


CUES = {
    'UiMove': (cue_ui_move, 0.30),
    'UiConfirm': (cue_ui_confirm, 0.50),
    'UiBack': (cue_ui_back, 0.40),
    'Place': (cue_place, 0.50),
    'Collect': (cue_collect, 0.42),
    'Rotate': (cue_rotate, 0.28),
    'DelayTick': (cue_delay_tick, 0.26),
    'Denied': (cue_denied, 0.40),
    'RunStart': (cue_run_start, 0.70),
    'RunReset': (cue_run_reset, 0.42),
    'Blocked': (cue_blocked, 0.32),
    'KeyMove': (cue_key_move, 0.55),
    'GlassBreak': (cue_glass_break, 0.75),
    'Crash': (cue_crash, 0.85),
    'BrickBreak': (cue_brick_break, 0.60),
    'Objective': (cue_objective, 0.50),
    'BoardComplete': (cue_board_complete, 0.85),
    'RunFailed': (cue_run_failed, 0.60),
    'LevelComplete': (cue_level_complete, 0.90),
}


# ---- Output -------------------------------------------------------------------------------------------------------

def finish(x, peak, fade_out=0.03):
    """DC block, fade the tail to silence, trim trailing silence, normalise to the cue's peak (linear, 0..1)."""
    x = dc_block(x)
    n_fade = min(len(x), int(fade_out * SR))
    for i in range(n_fade):
        x[len(x) - n_fade + i] *= 1.0 - (i + 1) / n_fade
    floor = 1e-4 * max(1e-9, max(abs(v) for v in x))
    end = len(x)
    while end > 1 and abs(x[end - 1]) < floor:
        end -= 1
    x = x[:max(end, int(0.02 * SR))]
    top = max(abs(v) for v in x) or 1.0
    return scaled(x, peak / top)


def write_wav(path, x):
    pcm = array.array('h', (max(-32767, min(32767, int(round(v * 32767.0)))) for v in x))
    if sys.byteorder != 'little':
        pcm.byteswap()
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())


def dominant_frequency(x, start=0.05, length=0.12, lo=60.0, hi=2000.0):
    """Autocorrelation pitch estimate over a window (for the report: are the strings in tune?)."""
    a = int(start * SR)
    seg = x[a:a + int(length * SR)]
    if len(seg) < 64:
        return 0.0
    best_lag, best = 0, 0.0
    for lag in range(int(SR / hi), int(SR / lo)):
        s = 0.0
        for i in range(0, len(seg) - lag, 2):
            s += seg[i] * seg[i + lag]
        if s > best:
            best, best_lag = s, lag
    return SR / best_lag if best_lag else 0.0


def describe(name, x):
    peak = max(abs(v) for v in x)
    rms = math.sqrt(sum(v * v for v in x) / len(x))
    db = lambda v: 20.0 * math.log10(max(v, 1e-9))
    return '%-22s %5.2f s  peak %6.1f dBFS  rms %6.1f dBFS' % (name, len(x) / SR, db(peak), db(rms))


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--out', default=os.path.join(here, 'wav'))
    parser.add_argument('--report', action='store_true', help='print length / level of each file and check the string tuning')
    parser.add_argument('--only', nargs='*', help='names to (re)write, e.g. Place Color_W')
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)

    jobs = [(name, fn, peak) for name, (fn, peak) in CUES.items()]
    for label, slots in COLORS.items():
        jobs.append(('Color_' + label, (lambda s=slots: color_chord(s)), 0.62))

    for name, fn, peak in jobs:
        if args.only and name not in args.only:
            continue
        x = finish(fn(), peak)
        path = os.path.join(args.out, 'SFX_%s.wav' % name)
        write_wav(path, x)
        line = describe('SFX_' + name, x)
        if args.report and name.startswith('Color_') and len(COLORS[name[6:]]) == 1:
            expected = SLOT_NOTES[COLORS[name[6:]]]
            line += '  pitch %.1f Hz (note %.1f)' % (dominant_frequency(x), expected)
        print(line)
    print('wrote %d files to %s' % (len(jobs) if not args.only else len(args.only), args.out))


if __name__ == '__main__':
    main()
