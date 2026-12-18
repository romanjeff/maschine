"""Writes the built-in presets from the collected synth data.

    python -I touchingpads/tools/make_presets.py

Reads only docs/synths/*.json and writes touchingpads/presets/*.txt, the same files every time. The knobs are the
first three suggested pages of the data. What was decided by hand stands in PRESETS below: change it there, or the
next run undoes it.
"""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NAME_LENGTH = 14
KNOBS = 24
# As in core/Preset.cpp: bank select, and the parts of NRPN messages. CC 6 is only refused together with an NRPN knob.
REFUSED_CCS = {0, 32, 38, *range(96, 102), *range(120, 128)}

# replace: knob number -> a parameter of a later page, where a page repeats a parameter or its CC cannot be used.
# rename:  clearer names than the data's shortName.
# spare:   knobs that need a channel of their own. They are written as comments, because on that channel they could
#          move another synth on the same MIDI output.
# notes:   the settings on the synth, from requiredSettings in the data.
# hints:   knobs that may surprise: one short line each.
# section: use only the parameters of this section of the data.
# keys:    the 24 knobs by name or id in the data, in order, instead of the first three suggested pages.
# extra:   knobs the data has no row for, by name: {"cc": n}. The range is 0-127.
# full_range: every knob is 0-127. Elektron and Dreadbox give no ranges, only third parties do.
# nrpn:    knobs of "keys" that are sent as NRPN with the range 0-127, although the data has a CC for them.
PRESETS = [
    {
        "file": "peak.txt",
        "data": "novation-peak.json",
        "name": "Peak",
        "pressure": "poly",
        "bank": "cc32 4    # CC 0 = 0, then CC 32 = 1 to 4 for banks A to D; verified on hardware 2026-12-17",
        "notes": [
            "Settings > MIDI CONTROL: MidiChan = the channel of the Sound",
            "Settings > MIDI ENABLE: CC/NRPN = Receive or Rec+Tran",
            "Settings > MIDI ENABLE: Bank/Patch = Receive or Rec+Tran, for banks and programs",
            "Bank: CC 0 = 0 and then CC 32 = bank, counted from 1 (A = 1 to D = 4), then the",
            "program change. CC 0 alone is ignored. Verified on hardware 2026-12-17.",
            "In each patch: a Mod Matrix slot with source AftTouch, a destination and",
            "some Depth. Without it, pressure does nothing.",
            "Firmware 2.2 or later, for fine steps on the knobs with two CCs",
        ],
        "hints": [
            "ModEnv1>Filter, LFO1>Filter: no effect in the middle",
            "Osc1 to Osc3 Shape: neutral in the middle",
        ],
        "replace": {17: "LFO 1 Rate", 20: "Filter Overdrive"},
        "rename": {
            "Filter ModEnv1 > Filter": "ModEnv1>Filter",
            "Amp Envelope Attack": "Amp Attack",
            "Amp Envelope Decay": "Amp Decay",
            "Amp Envelope Sustain": "Amp Sustain",
            "Amp Envelope Release": "Amp Release",
            "Delay Level": "Delay Level",
            "Reverb Level": "Reverb Level",
            "Oscillator 1 Manual Shape": "Osc1 Shape",
            "Oscillator 2 Manual Shape": "Osc2 Shape",
            "Oscillator 3 Manual Shape": "Osc3 Shape",
            "Mod Envelope 1 Attack": "ModEnv1 Attack",
            "Mod Envelope 1 Decay": "ModEnv1 Decay",
            "Mod Envelope 1 Sustain": "ModEnv1 Sust",
            "Mod Envelope 1 Release": "ModEnv1 Rel",
        },
    },
    {
        "file": "artemis.txt",
        "data": "dreadbox-artemis.json",
        "name": "Artemis",
        "pressure": "poly",
        "bank": "direct 8    # CC 0 = 0 to 7 for banks A to H; tested on hardware 2026-12-17",
        "programs": "64    # verified on hardware 2026-12-17: 64-127 are ignored",
        "setup": ["cc 31 6    # BASE: the knobs move the sound, not a modulation amount"],
        "notes": [
            "Firmware 1.2.0 or later",
            "Menu > CHANNEL = the channel of the Sound, not MPE",
            "Menu > CC IN = ON",
            "Menu > PC IN = ON, for program changes. Bank: CC 0 = bank number, A = 0 to H = 7,",
            "and 7 or more is H. A program change alone stays in the current bank.",
            "Menu > MOD MATRIX > AFTERTOUCH: at least one destination with an amount.",
            "Without it, pressure does nothing.",
        ],
        "hints": [
            "Sub/Noise: both silent in the middle, sub to one side, noise to the other",
            "Pulse Width: at maximum the square wave is silent",
            "VCO Mix: both oscillators equal in the middle",
            "VCO2 Tune: not shifted in the middle",
        ],
        "replace": {9: "LFO 1 RATE", 13: "LFO 1 VCF AMOUNT", 24: "HPF CUTOFF"},
        "rename": {"LPF CUT EG AMOUNT": "LPF EG Amount"},
    },
    {
        "file": "analog-four-mk2.txt",
        "data": "elektron-analog-four.json",
        "name": "Analog Four MKII",
        "pressure": "channel",
        "bank": "none",
        "notes": [
            "MIDI CONFIG > PORT CONFIG: INPUT FROM = the port in use,",
            "RECEIVE NOTES = on, RECEIVE CC/NRPN = on",
            "MIDI CONFIG > CHANNELS: the track's channel = the channel of the Sound",
            "In each Sound: give AFTERTOUCH destinations, or pressure does nothing.",
            "For chords: KIT > POLY CONFIG gives the track several voices",
        ],
        "hints": [
            "Overdrive: clean in the middle, distorts to both sides",
            "F1 Env Depth: no effect in the middle",
            "LFO1 Speed: zero in the middle, runs backwards below it",
            "LFO1 Depth A: no effect in the middle",
        ],
        # The second page is the macros: see spare.
        "replace": {
            9: "Osc1 Level", 10: "Osc1 Pulsewidth", 11: "Osc2 Level", 12: "Osc2 Pulsewidth",
            13: "Noise Level", 14: "Filter2 Frequency", 15: "Filter2 Resonance", 16: "Chorus Send Level",
            20: "LFO1 Speed", 22: "LFO1 Depth A",
        },
        "spare": {
            "channel": 8,
            "notes": [
                "The performance macros, to put in the place of eight other knobs: 24 is the most.",
                "Elektron does not say on which channel the synth receives them. 8 comes from a",
                "forum, as the usual PERF CHANNEL: try it, and change 'ch 8' if nothing moves.",
                "Nothing else on the same MIDI output may listen to that channel: these knobs",
                "would change its sound. A macro does nothing until it is set up in the kit.",
            ],
            "keys": [f"Performance Parameter {k}" for k in "ABCDEFGH"],
        },
        "rename": {
            "Filter1 Envelope Amount": "F1 Env Depth",
            "EnvF Attack Time": "FiltEnv Attack",
            "EnvF Decay Time": "FiltEnv Decay",
            "EnvF Sustain Level": "FiltEnv Sust",
            "EnvF Release Time": "FiltEnv Rel",
            "EnvA Attack Time": "Amp Attack",
            "EnvA Decay Time": "Amp Decay",
            "EnvA Sustain Level": "Amp Sustain",
            "EnvA Release Time": "Amp Release",
            "Osc1 Level": "Osc1 Level",
            "Osc1 Pulsewidth": "Osc1 PulseW",
            "Osc2 Level": "Osc2 Level",
            "Osc2 Pulsewidth": "Osc2 PulseW",
            "LFO1 Depth A": "LFO1 Depth A",
        },
    },
    {
        "file": "syntakt.txt",
        "data": "elektron-syntakt.json",
        "name": "Syntakt",
        "pressure": "channel",
        "bank": "none",
        "notes": [
            "MIDI CONFIG > PORT CONFIG: INPUT FROM = the port in use,",
            "RECEIVE NOTES = on, RECEIVE CC/NRPN = on",
            "MIDI CONFIG > CHANNELS: the track's channel = the channel of the Sound",
            "In each Sound: SETUP > AFTERTOUCH needs targets, or pressure does nothing.",
            "OS 1.40A or later",
            "Amp Sustain and Amp Release need AMP MODE = ADSR",
        ],
        "hints": [
            "Syn A to Syn H: the knobs A-H of the SYN page; the machine decides what they do",
            "Flt Env Depth: no effect in the middle",
            "Pan: centre in the middle",
            "LFO1 Speed: zero in the middle",
            "LFO1 Depth: no effect in the middle",
        ],
        # Knobs D and H are also on the first page of the data; here the row A-H stays whole.
        "replace": {5: "lfo_1_speed", 6: "lfo_1_depth", 18: "amp_pan"},
        "rename": {
            "filter_env_depth": "Flt Env Depth",
            **{f"syn_data_entry_knob_{k}": f"Syn {k.upper()}" for k in "abcdefgh"},
        },
    },
    {
        "file": "typhon.txt",
        "data": "dreadbox-typhon.json",
        "name": "Typhon",
        "pressure": "channel",
        "bank": "direct 4",
        "full_range": True,
        "replace": {},
        "notes": [
            "Firmware 4.2 or later. The CC numbers are those of 4.2: older firmware has other",
            "numbers (cutoff was CC 4), so these knobs would move the wrong things there.",
            "Menu > 10 Global settings > 1 Midi channels > Input = the channel of the Sound",
            "Menu > 10 > 3 Port Configuration > Inputs = the port in use",
            "Menu > 10 > 4 MIDI CC > CC IN = Enable, CC Handling = Overriding",
            "Menu > 6 Aftertouch: at least one target with an amount, saved in the preset.",
            "Without it, pressure does nothing. The manual lists only 'Aftertouch' and does not",
            "say which kind: channel pressure is the usual meaning, so it is used here.",
            "Bank and Program: Dreadbox's manual does not mention Bank Select. 'bank = direct 4'",
            "(CC 0 = 0 to 3 for banks A to D, then the program) is third-party information.",
            "Program send is off. To try it: Menu > 10 > 5 MIDI PC > PC IN = Enable.",
            "No NRPN or RPN is used anywhere: CC 98 to 101 are sequencer and effect controls here.",
        ],
        "hints": [
            "Filt EG Time, Amp EG Time: scale the envelope times, from 10 times slower to 6 times faster",
            "Osc2 Tune: the manual does not say where the middle is",
            "Resonance: the manual prints CC 71 as 'VCO RESONANCE'; taken as the filter's, so check it on the synth",
            "FX3 Mix is not here: its CC 97 is a part of NRPN messages, which a preset cannot send",
        ],
        "keys": [
            "CUTOFF", "VCO RESONANCE", "FILTER EG LEVEL", "FILTER FM",
            "FILTER TRACKING", "WAVESHAPE", "OSC2 OFFSET", "VCO LEVEL",
            "FILTER EG ATTACK", "FILTER EG DECAY", "FILTER EG SUSTAIN", "FILTER EG RELEASE",
            "VCA EG ATTACK", "VCA EG DECAY", "VCA EG SUSTAIN", "VCA EG RELEASE",
            "FILTER EG TIME", "VCA EG TIME", "FX1 HP CUTOFF", "FX1 HP RESONANCE",
            "FX1 MIX", "FX2 MIX", "FX2 FEED", "GLIDE",
        ],
        "rename": {
            "VCO RESONANCE": "Resonance", "FILTER EG LEVEL": "Filt EG Level", "FILTER FM": "Filter FM", "FILTER TRACKING": "Filt KeyTrk",
            "WAVESHAPE": "Wave", "OSC2 OFFSET": "Osc2 Tune", "VCO LEVEL": "VCO Level",
            "FILTER EG ATTACK": "Filt Attack", "FILTER EG DECAY": "Filt Decay",
            "FILTER EG SUSTAIN": "Filt Sustain", "FILTER EG RELEASE": "Filt Release",
            "VCA EG ATTACK": "Amp Attack", "VCA EG DECAY": "Amp Decay",
            "VCA EG SUSTAIN": "Amp Sustain", "VCA EG RELEASE": "Amp Release",
            "FILTER EG TIME": "Filt EG Time", "VCA EG TIME": "Amp EG Time",
            "FX1 HP CUTOFF": "HPF Cutoff", "FX1 HP RESONANCE": "HPF Reso",
            "FX1 MIX": "FX1 Mix", "FX2 MIX": "FX2 Mix", "FX2 FEED": "FX2 Feedback", "GLIDE": "Glide",
        },
    },
    {
        "file": "digitone-2.txt",
        "data": "elektron-digitone-2.json",
        "name": "Digitone II",
        "pressure": "channel",
        "bank": "none",
        "full_range": True,
        "replace": {},
        "notes": [
            "OS 1.12 or later",
            "SETTINGS > MIDI CONFIG > PORT CONFIG: INPUT FROM = the port in use,",
            "RECEIVE NOTES = on, RECEIVE CC/NRPN = on",
            "SETTINGS > MIDI CONFIG > CHANNELS: the track's channel = the channel of the Sound",
            "In each preset: PRESET SETUP > TRACK > AFTERTOUCH needs destinations, or pressure does",
            "nothing. Users report that only channel pressure works; the manual does not say.",
            "Only the Sound's own track: no knob of the FX control channel is here.",
            "A program change selects a pattern, not a sound: that is why Program send is off.",
            "It needs SETTINGS > MIDI CONFIG > SYNC > PRG CH RECEIVE = on.",
        ],
        "hints": [
            "Syn A to Syn H: knobs A-H of SYN page 1; the machine decides what they do",
            "Flt F: knob F of the filter page; the filter type decides what it does",
            "Flt Env Depth: bipolar, no effect in the middle",
            "Amp Sustain and Amp Release need AMP MODE = ADSR",
            "The manual prints CC 86 for both Amp Decay and Amp Sustain; Amp Sustain is sent as NRPN,",
            "and how the synth scales that is untested",
            "LFO1 Speed: bipolar, runs backwards below the middle",
            "LFO1 Depth: bipolar, no effect in the middle. LFO1 needs a destination on the synth",
        ],
        "extra": {f"Syn {k}": {"cc": 40 + i} for i, k in enumerate("ABCDEFGH")},
        "nrpn": ["AMP: Sustain Level"],
        "keys": [
            "FILTER: Frequency", "FILTER: Data entry knob F (machine dependent)", "FILTER: Env. Depth",
            "FX: Overdrive", "AMP: Attack Time", "AMP: Release Time", "FX: Delay Send", "FX: Reverb Send",
            *[f"Syn {k}" for k in "ABCDEFGH"],
            "FILTER: Attack Time", "FILTER: Decay Time", "FILTER: Sustain Level", "FILTER: Release Time",
            "AMP: Decay Time", "AMP: Sustain Level", "LFO1: Speed", "LFO1: Depth",
        ],
        "rename": {
            "FILTER: Frequency": "Cutoff", "FILTER: Data entry knob F (machine dependent)": "Flt F",
            "FILTER: Env. Depth": "Flt Env Depth", "FX: Overdrive": "Overdrive",
            "AMP: Attack Time": "Amp Attack", "AMP: Release Time": "Amp Release",
            "FX: Delay Send": "Delay Send", "FX: Reverb Send": "Reverb Send",
            "FILTER: Attack Time": "Flt Attack", "FILTER: Decay Time": "Flt Decay",
            "FILTER: Sustain Level": "Flt Sustain", "FILTER: Release Time": "Flt Release",
            "AMP: Decay Time": "Amp Decay", "AMP: Sustain Level": "Amp Sustain",
            "LFO1: Speed": "LFO1 Speed", "LFO1: Depth": "LFO1 Depth",
        },
    },
    {
        "file": "tonverk.txt",
        "section": "Audio tracks",
        "data": "elektron-tonverk.json",
        "name": "Tonverk",
        "pressure": "channel",
        "bank": "none",
        "full_range": True,
        "replace": {},
        "notes": [
            "OS 1.5.1 or later",
            "MIDI CONFIG > PORT CONFIG: INPUT FROM = the port in use, RECEIVE NOTES = on,",
            "RECEIVE CC/NRPN = on",
            "MIDI CONFIG > CHANNELS: the track's channel = the channel of the Sound, not OFF",
            "In each track: TRACK SETUP > TRIG > AFTERTOUCH needs targets, or pressure does",
            "nothing. Users report that only channel pressure works; the manual does not say.",
            "For an audio track (1-8) only, not a bus, send FX or mix track, and not with the",
            "Subtracks machine, which is controlled by NRPN.",
            "Amp Sustain and Amp Release need TRACK SETUP > ENVELOPE MODE = ADSR",
            "A program change selects a pattern, not a sound: that is why Program send is off.",
            "It needs MIDI CONFIG > SYNC > PROG CH RECEIVE = on.",
        ],
        "hints": [
            "Src1 A to Src2 A: knobs of the SRC pages; the machine decides what they do",
            "Src1 D (CC 19) is left out: it picks the sample or wavetable slot",
            "Src2 D (CC 27) is left out: it is the wavetable slot on Wavefinder, SHAP on Grainer,",
            "A.DTN on Waveswarmer",
            "Some Src knobs switch modes: Src1 B is PLAY MODE on Single Player and Stretcher",
            "Src2 A does nothing on machines with one SRC page",
            "Cutoff, Resonance: the Multimode filter, which Grainer and Stretcher also have",
            "Flt Attack to Flt Release: the filter envelope; on Grainer and Stretcher they are the",
            "shelving filter (LO.G, LO.F, HI.F, HI.G)",
            "Flt Env Depth: bipolar, no effect in the middle; on Grainer and Stretcher it is SPRD",
            "Pan: centre in the middle",
        ],
        "keys": [
            "FLTR Data entry knob E", "FLTR Data entry knob F", "FLTR Data entry knob H", "AMP overdrive",
            "AMP attack", "AMP release", "FX send amount 1", "FX send amount 2",
            "SRC 1 Data entry knob A", "SRC 1 Data entry knob B", "SRC 1 Data entry knob C",
            "SRC 1 Data entry knob E", "SRC 1 Data entry knob F", "SRC 1 Data entry knob G",
            "SRC 1 Data entry knob H", "SRC 2 Data entry knob A",
            "FLTR Data entry knob A", "FLTR Data entry knob B", "FLTR Data entry knob C",
            "FLTR Data entry knob D", "AMP decay", "AMP sustain", "AMP pan", "FX send amount 3",
        ],
        "rename": {
            "FLTR Data entry knob E": "Cutoff", "FLTR Data entry knob F": "Resonance",
            "FLTR Data entry knob H": "Flt Env Depth", "AMP overdrive": "Overdrive",
            "AMP attack": "Amp Attack", "AMP release": "Amp Release",
            "FX send amount 1": "Send 1", "FX send amount 2": "Send 2", "FX send amount 3": "Send 3",
            **{f"SRC 1 Data entry knob {k}": f"Src1 {k}" for k in "ABCEFGH"},
            "SRC 2 Data entry knob A": "Src2 A",
            "FLTR Data entry knob A": "Flt Attack", "FLTR Data entry knob B": "Flt Decay",
            "FLTR Data entry knob C": "Flt Sustain", "FLTR Data entry knob D": "Flt Release",
            "AMP decay": "Amp Decay", "AMP sustain": "Amp Sustain", "AMP pan": "Pan",
        },
    },
]


def parameters_of(data, section=None):
    """The parameters by what suggestedPages calls them: an id where there is one, else the name.
    With a section, only that one: Tonverk's tracks share names, and only its audio tracks are meant."""
    found = {}
    for p in data["parameters"]:
        if section is not None and p["section"] != section:
            continue
        key = p.get("id", p["name"])
        if key in found:
            raise SystemExit(f"{key} is in the data twice")
        found[key] = p
    return found


def sends(p, nrpn=False, full=False):
    """What the knob sends, and its range."""
    low, high, cc, fine = p["min"], p["max"], p["cc"], p["ccLsb"]
    if nrpn:  # the range is not in the manual: the whole of a 7-bit value
        return f"nrpn {p['nrpnMsb']} {p['nrpnLsb']}", 0, 127
    if full and cc is not None and fine is None:
        return f"cc {cc}", 0, 127
    if cc is None:
        return f"nrpn {p['nrpnMsb']} {p['nrpnLsb']}", low, high
    if fine is None or high <= 127:
        return f"cc {cc}", low, high
    if high == 16383:  # 14 bits: a pair gives the upper 8 of them
        low, high = low >> 6, 255
    return f"cc {cc} {fine}", low, high


def uses_nrpn(preset, key, p):
    return p["cc"] is None or key in preset.get("nrpn", ())


def knob_line(preset, key, p, channel=None):
    if not uses_nrpn(preset, key, p) and (p["cc"] in REFUSED_CCS or p["ccLsb"] in REFUSED_CCS):
        raise SystemExit(f"{preset['file']}: {key} sends CC {p['cc']}, which a preset cannot use")
    name = preset["rename"].get(key, p["shortName"])[:NAME_LENGTH].strip()
    what, low, high = sends(p, key in preset.get("nrpn", ()), preset.get("full_range", False))
    own = f" | ch {channel}" if channel else ""
    return f"knob = {name} | {what} | {low}-{high}{own}"


def make(preset):
    data = json.loads((ROOT / "docs/synths" / preset["data"]).read_text(encoding="utf-8"))
    parameters = parameters_of(data, preset.get("section"))
    for name, row in preset.get("extra", {}).items():
        parameters[name] = {"shortName": name, "ccLsb": None, "nrpnMsb": None, "nrpnLsb": None, "min": 0, "max": 127, **row}
    keys = list(preset["keys"]) if "keys" in preset else []
    for page in data["suggestedPages"][:3] if "keys" not in preset else []:
        keys += page.get("parameterIds", page["parameters"])
    for knob, key in preset["replace"].items():
        keys[knob - 1] = key
    if len(keys) != KNOBS or len(set(keys)) != KNOBS:
        raise SystemExit(f"{preset['file']}: {len(keys)} knobs, {len(set(keys))} different ones")

    if any(parameters[k]["cc"] == 6 and not uses_nrpn(preset, k, parameters[k]) for k in keys) and any(
            uses_nrpn(preset, k, parameters[k]) for k in keys):
        raise SystemExit(f"{preset['file']}: CC 6 and an NRPN do not go together")

    lines = [f"# {data['manufacturer']} {preset['name']}. Made by tools/make_presets.py from docs/synths/{preset['data']}.", "#",
             "# On the synth:"]
    lines += [f"#   {note}" for note in preset["notes"]]
    if "hints" in preset:
        lines += ["#", "# Good to know:"] + [f"#   {hint}" for hint in preset["hints"]]
    lines += ["", f"name = {preset['name']}", f"pressure = {preset['pressure']}", "program send = no",
              f"bank = {preset['bank']}"]
    if "programs" in preset:
        lines.append(f"programs = {preset['programs']}")
    lines += [f"setup = {message}" for message in preset.get("setup", [])]
    for i, key in enumerate(keys):
        if i % 8 == 0:
            lines += ["", f"# Page {i // 8 + 2}"]
        lines.append(knob_line(preset, key, parameters[key]))
    if spare := preset.get("spare"):
        lines += [""] + [f"# {note}" for note in spare["notes"]] + ["#"]
        lines += ["# " + knob_line(preset, key, parameters[key], spare["channel"]) for key in spare["keys"]]
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    for entry in PRESETS:
        (ROOT / "touchingpads/presets" / entry["file"]).write_text(make(entry), encoding="ascii", newline="\n")
