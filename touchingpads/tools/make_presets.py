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
PRESETS = [
    {
        "file": "peak.txt",
        "data": "novation-peak.json",
        "name": "Peak",
        "pressure": "poly",
        "bank": "none",
        "notes": [
            "Settings > MIDI CONTROL: MidiChan = the channel of the Sound",
            "Settings > MIDI ENABLE: CC/NRPN = Receive or Rec+Tran",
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
        "bank": "spread 8",
        "setup": ["cc 31 6    # BASE: the knobs move the sound, not a modulation amount"],
        "notes": [
            "Firmware 1.2.0 or later",
            "Menu > CHANNEL = the channel of the Sound, not MPE",
            "Menu > CC IN = ON",
            "Menu > PC IN = ON, for program changes",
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
]


def parameters_of(data):
    """The parameters by what suggestedPages calls them: an id where there is one, else the name."""
    found = {}
    for p in data["parameters"]:
        key = p.get("id", p["name"])
        if key in found:
            raise SystemExit(f"{key} is in the data twice")
        found[key] = p
    return found


def sends(p):
    """What the knob sends, and its range."""
    low, high, cc, fine = p["min"], p["max"], p["cc"], p["ccLsb"]
    if cc is None:
        return f"nrpn {p['nrpnMsb']} {p['nrpnLsb']}", low, high
    if fine is None or high <= 127:
        return f"cc {cc}", low, high
    if high == 16383:  # 14 bits: a pair gives the upper 8 of them
        low, high = low >> 6, 255
    return f"cc {cc} {fine}", low, high


def knob_line(preset, key, p, channel=None):
    if p["cc"] in REFUSED_CCS or p["ccLsb"] in REFUSED_CCS:
        raise SystemExit(f"{preset['file']}: {key} sends CC {p['cc']}, which a preset cannot use")
    name = preset["rename"].get(key, p["shortName"])[:NAME_LENGTH].strip()
    what, low, high = sends(p)
    own = f" | ch {channel}" if channel else ""
    return f"knob = {name} | {what} | {low}-{high}{own}"


def make(preset):
    data = json.loads((ROOT / "docs/synths" / preset["data"]).read_text(encoding="utf-8"))
    parameters = parameters_of(data)
    keys = []
    for page in data["suggestedPages"][:3]:
        keys += page.get("parameterIds", page["parameters"])
    for knob, key in preset["replace"].items():
        keys[knob - 1] = key
    if len(keys) != KNOBS or len(set(keys)) != KNOBS:
        raise SystemExit(f"{preset['file']}: {len(keys)} knobs, {len(set(keys))} different ones")

    if any(parameters[k]["cc"] == 6 for k in keys) and any(parameters[k]["cc"] is None for k in keys):
        raise SystemExit(f"{preset['file']}: CC 6 and an NRPN do not go together")

    lines = [f"# {data['manufacturer']} {preset['name']}. Made by tools/make_presets.py from docs/synths/{preset['data']}.", "#",
             "# On the synth:"]
    lines += [f"#   {note}" for note in preset["notes"]]
    if "hints" in preset:
        lines += ["#", "# Good to know:"] + [f"#   {hint}" for hint in preset["hints"]]
    lines += ["", f"name = {preset['name']}", f"pressure = {preset['pressure']}", "program send = no",
              f"bank = {preset['bank']}"]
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
