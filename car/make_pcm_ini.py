#!/usr/bin/env python3
"""make_pcm_ini.py [--update] <car's carplay.ini> <out>

The head unit's CarPlay receiver offers the iPhone only the audio formats listed in [Audio] FormatSupport lines of
/var/opt/conn/carplay/carplay.ini. The car's file lists only AAC-ELD / AAC-LC (the wireless set), and over the cable
the iPhone opens no audio stream at all (car 2026-11-27). This adds uncompressed 16-bit PCM lines - the wired set the
working upstream receiver offers (xcertplay CarPlayAudioFormats) - and keeps every existing line, so wireless keeps its
AAC. RE of the parser: docs/research/audio-pcm-re-2026-11-27.md.

Parser facts the lines rely on (libconn_carplay.so CCarPlayServiceCore::readConfig):
  Stream: MainAudio (100) | AltAudio (101) | MainHighAudio (102); Type: any string, one format mask per Type
  Format: PCM -> 'lpcm' (also ALAC, AACLC, AACELD, OPUS); Bit compared as the string "16" or "24"; SR, Channel: atoi
  InLatency / OutLatency: atoi (microseconds)

Microphone (issue #2, a car report from NBTevo_Y22292I): the types that open the car's microphone (default,
compatibility, telephony, speechRecognition) apparently use the same per-type format mask for the input. The head unit
fills the microphone only at the rates of its own AAC lines, 16 and 24 kHz (speechRecognition: 24 only). When 44.1 kHz
was offered, a recording app took it, and the recording came back pitched up and choppy. So those types get PCM only at
the car's own rates, each with the car's latencies for that rate. The output-only types (media, alert, AltAudio) keep
the wired set.

Without --update: fails (exit 1) if the input has no [Audio] section or already has PCM lines.
With --update: the input must hold this script's PCM block (from any version of it) and no other PCM line. The block
is replaced by the current one and nothing else changes, so [iAP2] LibPath stays as it is. Fails (exit 1) if the block
is the current one already.
"""
import sys

MARK = "# --- wired CarPlay: uncompressed PCM (added by make_pcm_ini.py) ---"

END = "# --- end of the PCM lines ---"

# (stream, type, [(sample rate, channels)], in latency, out latency). Latencies are those of the car's own lines of that
# type (and rate, for the microphone types); compatibility has no line in the car's file and takes default's.
PCM = [
    # Types that open the microphone: only the car's own rates, mono
    ("MainAudio", "default", [(16000, 1)], 95000, 151000),
    ("MainAudio", "default", [(24000, 1)], 83400, 140000),
    ("MainAudio", "compatibility", [(16000, 1)], 95000, 151000),
    ("MainAudio", "compatibility", [(24000, 1)], 83400, 140000),
    ("MainAudio", "telephony", [(16000, 1)], 145000, 201000),
    ("MainAudio", "telephony", [(24000, 1)], 133400, 190000),
    ("MainAudio", "speechRecognition", [(24000, 1)], 133400, 190000),
    # Output only: the wired set of the original project
    ("MainAudio", "media", [(44100, 2), (48000, 2)], 0, 131000),
    ("MainAudio", "alert", [(44100, 1), (44100, 2), (48000, 1), (48000, 2)], 0, 50000),
    ("AltAudio", "default", [(44100, 1), (44100, 2), (48000, 1), (48000, 2)], 0, 131000),
    ("AltAudio", "compatibility", [(44100, 1), (44100, 2), (48000, 1), (48000, 2)], 0, 131000),
]


def pcm_lines():
    out = [MARK]
    for stream, typ, fmts, lin, lout in PCM:
        for sr, ch in fmts:
            out.append("FormatSupport=Stream:%s;Type:%s;Format:PCM;SR:%d;Bit:16;Channel:%d;InLatency:%d;OutLatency:%d"
                       % (stream, typ, sr, ch, lin, lout))
    out.append(END)
    return out


def add(lines):
    if any("Format:PCM" in l for l in lines):
        sys.exit("already has PCM lines: nothing to do")
    try:
        a = next(i for i, l in enumerate(lines) if l.strip() == "[Audio]")
    except StopIteration:
        sys.exit("no [Audio] section")
    # after the section's last FormatSupport line
    last = a
    for i in range(a + 1, len(lines)):
        if lines[i].strip().startswith("["):
            break
        if lines[i].startswith("FormatSupport="):
            last = i
    print("%d PCM lines added after line %d" % (len(pcm_lines()) - 2, last + 1))
    return lines[:last + 1] + pcm_lines() + lines[last + 1:]


def update(lines):
    starts = [i for i, l in enumerate(lines) if l == MARK]
    ends = [i for i, l in enumerate(lines) if l == END]
    if len(starts) != 1 or len(ends) != 1 or ends[0] < starts[0]:
        sys.exit("no single PCM block of make_pcm_ini.py: nothing to do")
    a, b = starts[0], ends[0]
    if any("Format:PCM" in l for l in lines[:a] + lines[b + 1:]):
        sys.exit("PCM lines outside the block of make_pcm_ini.py: nothing to do")
    if lines[a:b + 1] == pcm_lines():
        sys.exit("the PCM block is the current one already: nothing to do")
    print("PCM block replaced: %d lines out, %d in" % (b - a - 1, len(pcm_lines()) - 2))
    return lines[:a] + pcm_lines() + lines[b + 1:]


def main():
    args = sys.argv[1:]
    upd = args[:1] == ["--update"]
    if upd:
        args = args[1:]
    if len(args) != 2:
        sys.exit(__doc__)
    src = open(args[0], "rb").read()
    crlf = b"\r\n" in src
    text = src.decode("latin1")
    lines = text.replace("\r\n", "\n").split("\n")
    new = update(lines) if upd else add(lines)
    data = "\n".join(new)
    if crlf:
        data = data.replace("\n", "\r\n")
    open(args[1], "wb").write(data.encode("latin1"))


main()
