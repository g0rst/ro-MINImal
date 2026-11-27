#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""neur0funk's manual, apart from the others: German and English, dressed as a lab's printout (black, an
oscilloscope's grid, toxic green, glitches in magenta and cyan, monospaced). Tables come from the firmware's code
(manual/codefacts.py).

    python3 manual/neur0funk.py      ->  docs/neur0funk.html
"""
import html
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from codefacts import facts, pct, pan  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
F = facts()
LANGS = ("de", "en")
ST = F["style"]["neu"]
NOTE = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"][ST["root"] % 12]


def L(de, en):
    return {"de": de, "en": en}


UI = {
    "sub": L(f"neurofunk · drum &amp; bass · {ST['bpm']} bpm · der sechste stil in ro:MINImal",
             f"neurofunk · drum &amp; bass · {ST['bpm']} bpm · the sixth style inside ro:MINImal"),
    "toc": L("inhalt", "contents"),
    "emu": L("▶ im fm-1-emulator: HOME halten, neur0funk wählen",
             "▶ in the fm-1 emulator: hold HOME, choose neur0funk"),
    "greet": L("Für alle, die bei 174 noch rechnen können. <b>Messung beendet. Bass läuft.</b>",
               "For everyone who can still count at 174. <b>Measurement over. Bass running.</b>"),
    "th_track": L(["taste", "spur", "rolle"], ["key", "track", "role"]),
    "th_knob": L(["regler", "name", "werk"], ["knob", "name", "factory"]),
    "th_mix": L(["spur", "pegel", "pan", "delay", "hall", "duck"], ["track", "level", "pan", "delay", "reverb", "duck"]),
    "black": L("schwarz", "black"),
}

ROLE = [
    L("memeteks Kick als Drum-&-Bass-Kick: kurzer Fall, lauter Klick, wenig Drive; der Two-Step (oder Neuros Kick vor der Drei)",
      "memetek's kick played as a drum & bass kick: a short fall, a loud click, little drive; the two-step (or neuro's kick before three)"),
    L("der Reese, ein sprechender Bass: verstimmte Sägezähne, verzerrt, durch Vokal-Formanten gefahren, ein Flanger, darunter ein sauberer Sinus",
      "the reese, a talking bass: detuned saws, distorted, swept through a vowel's formants, a flanger, a clean sine under it"),
    L("Achtel auf dem Offbeat, ab und zu Sechzehntel, am Taktende manchmal offen",
      "eighths on the off-beat, sixteenths now and then, at the bar's end sometimes open"),
    L("die Snare in drei Schichten (Crack, Körper, Schweif): auf zwei und vier, Geister drumherum",
      "the snare in three layers (crack, body, tail): on two and four, ghosts around it"),
    L("STAB: dunkle Moll-Akkorde, sparsam", "STAB: dark minor chords, sparse"),
    L("Rauschen als Riser über einen Takt, kommt stumm", "noise as a riser over a bar, comes muted"),
]

S = []


def sec(de, en, *blocks):
    S.append((L(de, en), blocks))


sec("Was das ist", "What it is",
    ("p", L("<b>neur0funk</b> ist der sechste Stil in ro:MINImal: Neurofunk, der dunkle, technische Drum &amp; Bass, "
            "der Ende der Neunziger aus Techstep kam (Ed Rush &amp; Optical, später Noisia). Dieselbe Maschine, andere "
            f"Stimmen, andere Regeln. Er startet mit {ST['bpm']} BPM in {NOTE}-Moll.",
            "<b>neur0funk</b> is the sixth style in ro:MINImal: neurofunk, the dark, technical drum &amp; bass that grew "
            "out of techstep in the late nineties (Ed Rush &amp; Optical, later Noisia). The same machine, other voices, "
            f"other rules. It starts at {ST['bpm']} BPM in {NOTE} minor.")),
    ("tape", L("Ein Versuch, kein Produkt. Der Reese ist die teuerste Stimme der Firmware: mit GRAIN auf zwei Spuren "
               "wird es für den FM-1 knapp.",
               "An experiment, not a product. The reese is the firmware's most expensive voice: with GRAIN on two "
               "tracks the FM-1 runs short.")))

sec("Musiktheorie, kurz", "Theory, briefly",
    ("ul", [L("<b>Tempo</b>: Drum &amp; Bass liegt bei 170 bis 176 BPM, 174 ist der Bezugspunkt. Gerade, kein Swing.",
              "<b>Tempo</b>: drum &amp; bass sits at 170 to 176 BPM, 174 is the reference. Straight, no swing."),
            L("<b>Two-Step</b>: Kick auf der Eins, Snare auf zwei und vier, die zweite Kick auf dem „und“ der Drei. Im "
              "Neuro oft auf die letzte Sechzehntel vor der Drei gezogen.",
              "<b>Two-step</b>: kick on the one, snare on two and four, the second kick on the “and” of three. In neuro "
              "often pulled to the last sixteenth before three."),
            L("<b>Geister-Snares</b>: leise Schläge um die Hauptschläge geben die Bewegung. Die Snare selbst ist im Neuro "
              "hochgestimmt.",
              "<b>Ghost snares</b>: quiet hits around the main ones give the movement. The snare itself is pitched up in neuro."),
            L("<b>Reese</b>: verstimmte Sägezähne, das Schweben. Dann verzerren, dann filtern: Formantfilter lassen ihn "
              "sprechen (Vokale), Flanger und Kamm geben das Reißen. Der Sub bleibt ein sauberer Sinus, getrennt von der "
              "verzerrten Mitte.",
              "<b>Reese</b>: detuned saws, the beating. Then distort, then filter: formant filters make it talk (vowels), a "
              "flanger and a comb give the tearing. The sub stays a clean sine, apart from the distorted mids."),
            L("<b>Snare</b>: drei Schichten, Anschlag, Körper um 120 bis 220 Hz, Rauschschweif; zusammen verzerrt und "
              "komprimiert, etwas Raum.",
              "<b>Snare</b>: three layers, the transient, a body around 120 to 220 Hz, a noise tail; ground and compressed "
              "together, some room."),
            L("<b>Tonart</b>: Moll. Der Reese bleibt meist auf dem Grundton, die kleine Sexte und die Quinte bringen die "
              "Bedrohung, die kleine Terz und die Oktave die Bewegung.",
              "<b>Key</b>: minor. The reese mostly stays on the root, the minor sixth and the fifth bring the menace, the "
              "minor third and the octave the movement.")]))

sec("Rein und raus", "In and out",
    ("ol", [L("<b>HOME</b> 0,6 Sekunden halten: die Genre-Liste. Mit einem Regler auf <b>neur0funk</b> scrollen und HOME drücken (oder gleich die weiße Taste 6). <b>GLO</b> 2 Sekunden halten springt in ein zufälliges Genre, vielleicht dieses.",
              "Hold <b>HOME</b> 0.6 seconds: the list of genres. Scroll to <b>neur0funk</b> with any knob and press HOME (or white key 6 straight away). Hold <b>GLO</b> 2 seconds for a genre at random, maybe this one."),
            L("Die Röhre zieht sich zusammen. Ein Oszilloskop: Ein reiner Sinus, eine zweite Welle schwebt dazu, beide "
              "verbiegen sich zum Reese, Bildzeilen rutschen weg, Linien blitzen Magenta und Cyan. Dann kommt der Name "
              "Buchstabe für Buchstabe, in Farben zerlegt, und rastet ein, die 0 giftgrün.",
              "The tube collapses. An oscilloscope: a pure sine, a second wave beats against it, both bend into a reese, "
              "rows of the picture slip, lines flash magenta and cyan. Then the name comes letter by letter, split into "
              "colours, and locks, its 0 toxic green."),
            L("Neuer Groove in neur0funk.", "A new groove in neur0funk."),
            L("Hinaus genauso: HOME halten und ein anderes Genre wählen, oder GLO 2 Sekunden halten für eines per Zufall. Jeder Druck überspringt die Show. Spur leeren (schwarze Taste 7) 2 Sekunden halten: <b>fr3i</b>, ein leeres Projekt, die Spuren behalten die Stimmen dieses Genres und lassen sich mit anderen Genres mischen.",
              "Out the same way: hold HOME and choose another genre, or hold GLO 2 seconds for one at random. Any touch skips the show. Hold CLEAR (black key 7) 2 seconds: <b>fr3i</b>, an empty project; the tracks keep this genre's voices and mix with other genres.")]))

sec("Warnung", "Warning",
    ("ul", [L("Neu. Lief bisher nur im Simulator.", "New. Has run in the simulator only."),
            L("Custom-Firmware kann ein Gerät unbrauchbar machen. Kenne den Weg zurück zur M-VAVE-Firmware.",
              "Custom firmware can brick a device. Know the way back to M-VAVE's firmware.")]))

sec("Die sechs Spuren", "The six tracks", ("gen", "tracks"))

sec("Klänge ab Werk", "Factory sounds",
    ("p", L("Aus dem Code gelesen. <b>EDIT</b> öffnet SOUND, nochmal <b>EDIT</b> SOUND 2. REESE: VOWEL der Vokal, um den "
            "er spricht (U, O, A, E); MOVE wie weit er sich bewegt: jede Note fährt in die andere Richtung, dazu ein Wackeln "
            "im Achtel (auf einem Akzent im Sechzehntel) und der Flanger; DIRT die Verzerrung davor; DECAY die Länge; "
            "DETUNE auf SOUND 2 das Schweben. SNARE: DECAY der Schweif, TONE der Körper, SNAP wie viel Schweif, CRACK der "
            "Anschlag, CLICK auf SOUND 2 der Punch des Körpers.",
            "Read from the code. <b>EDIT</b> opens SOUND, <b>EDIT</b> again SOUND 2. REESE: VOWEL is the vowel it speaks "
            "around (U, O, A, E); MOVE how far it moves: each note sweeps the other way, plus a wobble on the eighths (on an "
            "accent the sixteenths) and the flanger; DIRT the distortion before; DECAY the length; DETUNE on SOUND 2 the "
            "beating. SNARE: DECAY the tail, TONE the body, SNAP how much tail, CRACK the attack, CLICK on SOUND 2 the "
            "body's punch.")),
    ("gen", "knobs"), ("gen", "mix"))

sec("Die Regeln", "The rules",
    ("ul", [L("<b>KICK</b>: beim Laden der Two-Step (1 und das „und“ der 3), sonst einer von vier: Two-Step, Neuro (vor "
              "der 3), mit Schub vorn, Doppel auf der 3.",
              "<b>KICK</b>: on loading the two-step (1 and the “and” of 3), else one of four: two-step, neuro (before 3), "
              "a push up front, a double on 3."),
            L("<b>REESE</b>: eine von vier Phrasen (Stöße mit den Kicks, Oktav-Schnipser, lang rollend, stotternd) auf "
              "Grundton, kleiner Sexte, Quinte, kleiner Terz, Oktave; die Eins betont.",
              "<b>REESE</b>: one of four phrases (stabs with the kicks, octave flicks, long and rolling, stuttering) on "
              "root, minor sixth, fifth, minor third, octave; the one accented."),
            L("<b>HAT</b>: alle Achtel, Sechzehntel in die Snares, die letzte Achtel manchmal offen.",
              "<b>HAT</b>: all the eighths, sixteenths into the snares, the last eighth sometimes open."),
            L("<b>SNARE</b>: zwei und vier betont, Geister auf 8, 10, 12, 15, 16 (leise).",
              "<b>SNARE</b>: two and four accented, ghosts on 8, 10, 12, 15, 16 (quiet)."),
            L("<b>Spielvariationen</b>: bei jedem Patternwechsel und alle vier Takte würfelt jede Spur mit 30–50 %: die "
              "Snare rollt in die nächste Phrase und bekommt Geister, der Reese springt Oktaven und verschiebt Akzente, die "
              "Kick setzt vor der Eins aus. WORK PROD spielt alles wie geschrieben.",
              "<b>Play variations</b>: at each change of pattern and every four bars each track throws at 30–50 %: the "
              "snare rolls into the next phrase and gets ghosts, the reese jumps octaves and moves accents, the kick drops "
              "out before the one. WORK PROD plays everything as written."),
            L("Dazu verdoppeln Hats und Snare ab und zu einen Schlag (RATCH), der Reese geht eine Stufe weiter (STEP). <b>Fill</b> (GENRE) vor einem Patternwechsel: der Snare-Roll in Achteln, dann Sechzehnteln, in eine stille Kick. <b>B</b> bekommt Ghost-Snares und eine synkopierte Kick, <b>C</b> Sechzehntel-Hats und einen hohen Reese, <b>D</b> geht in Halftime (Snare auf die 3), dunkler. PATTERN (SEQ viermal): LENGTH, SWING, TRANSP, DENSITY je Pattern.",
              "Also hats and snare now and then double a hit (RATCH), the reese moves a step on (STEP). <b>Fill</b> (GENRE) before a change of pattern: the snare roll in eighths, then sixteenths, into a silent kick. <b>B</b> gets ghost snares and a syncopated kick, <b>C</b> sixteenth hats and a high reese, <b>D</b> goes half time (the snare on the 3), darker. PATTERN (SEQ four times): LENGTH, SWING, TRANSP, DENSITY per pattern.")]))

sec("Live spielen", "Playing live",
    ("p", L("<b>VOX</b>: die fünfte Engine (GROOVE 2, Regler 1 oder 2 ganz rechts) ist eine Stimme aus Formantsynthese: "
            "Vocal Chops auf den Sechzehnteln vor den Snares, auf den Tönen des Akkords.",
            "<b>VOX</b>: the fifth engine (GROOVE 2, knob 1 or 2 all the way right) is a voice made by formant synthesis: "
            "vocal chops on the sixteenths before the snares, on the chord's tones.")),
    ("ul", [L("<b>Der Drop</b>: im Mixer (ENV 0,6 s) schwarze Taste 2 halten – der Reese weg, nur Drums; loslassen.",
              "<b>The drop</b>: in the mixer (ENV 0.6 s) hold black key 2 – the reese gone, drums alone; let go."),
            L("<b>Riser</b>: RISER reinholen (schwarze Taste 6 im Mixer), einen Takt vor dem Drop.",
              "<b>Riser</b>: bring RISER in (black key 6 in the mixer), a bar before the drop."),
            L("<b>Sprechen lassen</b>: REESE VOWEL langsam drehen, MOVE hoch, DIRT für mehr Knurren.",
              "<b>Make it talk</b>: turn REESE VOWEL slowly, MOVE up, DIRT for more growl.")]))

sec("Rezepte", "Recipes",
    ("ul", [L("<b>Techstep</b>: REESE MOVE 30, DIRT 40, DETUNE 30; SNARE TONE 50.", "<b>Techstep</b>: REESE MOVE 30, DIRT 40, DETUNE 30; SNARE TONE 50."),
            L("<b>Labor</b>: REESE MOVE 120, DIRT 120, VOWEL 90.", "<b>Lab</b>: REESE MOVE 120, DIRT 120, VOWEL 90."),
            L("<b>Halftime</b>: TEMPO 87, die Snare nur auf Step 9.", "<b>Halftime</b>: TEMPO 87, the snare on step 9 alone.")]))

sec("Kleingedrucktes", "Small print",
    ("ul", [L("Im Simulator gezählt: im schlimmsten Fall 2 386 Instruktionen pro Sample, mit GRAIN auf zwei Spuren 3 072: "
              "die teuerste Kombination der Firmware. Am Gerät nicht gemessen.",
              "Counted in the simulator: at worst 2,386 instructions a sample, with GRAIN on two tracks 3,072: the firmware's "
              "most expensive combination. Not measured on the device."),
            L("Ohne suom1saundi gebaut (ROMI_SUOMI=0) gibt es neur0funk nicht.", "Built without suom1saundi (ROMI_SUOMI=0) there is no neur0funk."),
            L("Kick und Hats nach memetek, mit Erlaubnis des Autors. MIT-Lizenz. Nicht mit M-VAVE verbunden.",
              "Kick and hats after memetek, by its author's leave. MIT licence. Not affiliated with M-VAVE.")]))


def table(head, rows):
    th = "".join(f"<th>{html.escape(h)}</th>" for h in head)
    tr = "".join("<tr>" + "".join(f"<td>{c}</td>" for c in r) + "</tr>" for r in rows)
    return f'<div class="tw"><table><thead><tr>{th}</tr></thead><tbody>{tr}</tbody></table></div>'


def gen(name, lang):
    trk = F["tracks"]["neu"]
    if name == "tracks":
        return table(UI["th_track"][lang], [(f"{UI['black'][lang]} {t + 1}", f"<b>{trk[t]}</b>", ROLE[t][lang]) for t in range(6)])
    if name == "knobs":
        out = []
        for t in range(4):
            d = F["neu_def"][t]
            q = [24, d[8], 105 if t == 0 else 0, 0]
            rows = [(f"EDIT K{k + 1}", f"<b>{n}</b>", str(v)) for k, (n, v) in enumerate(zip(F["sound"]["neu"][t], d[:4]))]
            rows += [(f"EDIT² K{k + 1}", f"<b>{n}</b>", str(v - 24 if n == "PITCH" else v))
                     for k, (n, v) in enumerate(zip(F["sound2"]["neu"][t], q))]
            out.append(f"<h3>{trk[t]}</h3>" + table(UI["th_knob"][lang], rows))
        return "".join(out)
    if name == "mix":
        rows = [(f"<b>{trk[t]}</b>", pct(F["neu_def"][t][4]), pan(F["neu_def"][t][5]), pct(F["neu_def"][t][6]),
                 pct(F["neu_def"][t][7]), pct(F["neu_sc"][t])) for t in range(4)]
        return "<h3>mix</h3>" + table(UI["th_mix"][lang], rows)
    raise KeyError(name)


CSS = """
:root{--bg:#050807;--ink:#d8efe6;--grn:#00ffb0;--dim:#0b3b2c;--mag:#ff28a0;--cya:#28c8ff;--soft:#6f9c8c}
*{box-sizing:border-box}
body{margin:0;color:var(--ink);font:15px/1.6 "Share Tech Mono",ui-monospace,monospace;background:var(--bg);
 background-image:linear-gradient(rgba(0,255,176,.06) 1px,transparent 1px),linear-gradient(90deg,rgba(0,255,176,.06) 1px,transparent 1px);
 background-size:24px 24px}
body:after{content:"";position:fixed;inset:0;pointer-events:none;background:repeating-linear-gradient(0deg,rgba(0,0,0,.18) 0 1px,transparent 1px 3px)}
.wrap{max-width:860px;margin:0 auto;padding:0 16px 80px}
.top{display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap;font-size:13px;padding:12px 0;color:var(--soft)}
.langs a{color:var(--grn);text-decoration:none;border:1px solid var(--grn);padding:3px 10px;margin-left:6px}
.langs a[aria-current="true"]{background:var(--grn);color:var(--bg)}
header.scope{margin:18px 0 10px;padding:22px 20px;border:1px solid var(--grn);background:rgba(0,30,20,.6);box-shadow:0 0 24px rgba(0,255,176,.15)}
.wave{width:100%;height:110px;display:block;margin-bottom:8px}
.wave path{fill:none;stroke:var(--grn);stroke-width:2.5;filter:drop-shadow(0 0 4px rgba(0,255,176,.8))}
h1{margin:0;font:400 clamp(44px,12vw,104px)/1 "Major Mono Display","Share Tech Mono",monospace;letter-spacing:.02em;
 text-shadow:-3px 0 var(--mag),3px 0 var(--cya)}
h1 .z{color:var(--grn)}
.sub{margin:10px 0 0;font-size:14px;text-transform:uppercase;letter-spacing:.12em;color:var(--soft)}
.emu{display:inline-block;margin-top:16px;color:var(--bg);background:var(--grn);padding:7px 12px;text-decoration:none}
.toc{margin:26px 0;padding:12px 16px;border-left:3px solid var(--grn);background:rgba(0,255,176,.05);columns:2 220px}
.toc b{display:block;color:var(--grn);text-transform:uppercase}
.toc a{display:block;color:var(--ink)}
section{margin:44px 0 0}
h2{margin:0 0 12px;padding:4px 0;border-bottom:1px solid var(--dim);font:400 24px/1.2 "Major Mono Display","Share Tech Mono",monospace;color:var(--ink)}
h2 .n{color:var(--grn);margin-right:12px}
h2:hover{text-shadow:-2px 0 var(--mag),2px 0 var(--cya)}
h3{font-weight:400;margin:24px 0 6px;color:var(--grn);text-transform:uppercase}
p,li{max-width:72ch}
b{color:#fff}
.tape{display:block;margin:20px 0;padding:12px 16px;border:1px dashed var(--mag);color:var(--ink);max-width:62ch;background:rgba(255,40,160,.06)}
.tw{overflow-x:auto;margin:8px 0 16px}
table{border-collapse:collapse;min-width:100%}
th{color:var(--grn);text-align:left;padding:6px 10px;font-weight:400;text-transform:uppercase;font-size:13px;border-bottom:1px solid var(--grn)}
td{border-bottom:1px solid var(--dim);padding:5px 10px;vertical-align:top}
.greet{margin:56px 0 0;padding:18px;text-align:center;border:1px solid var(--grn)}
.greet b{display:block;margin-top:6px;color:var(--grn);font-size:20px;text-shadow:-2px 0 var(--mag),2px 0 var(--cya)}
footer{margin-top:24px;font-size:13px;color:var(--soft);text-align:center}
footer a{color:var(--grn)}
@media (prefers-reduced-motion:reduce){*{animation:none!important}}
"""


def render(lang):
    toc, body = [], []
    for i, (head, blocks) in enumerate(S):
        hid = f"{lang}-{i + 1}"
        toc.append(f'<a href="#{hid}">{i + 1:02d} · {head[lang]}</a>')
        body.append(f'<section><h2 id="{hid}"><span class="n">{i + 1:02d}</span>{head[lang]}</h2>')
        for b in blocks:
            if b[0] == "p":
                body.append(f"<p>{b[1][lang]}</p>")
            elif b[0] == "tape":
                body.append(f'<aside class="tape">{b[1][lang]}</aside>')
            elif b[0] in ("ul", "ol"):
                body.append(f"<{b[0]}>" + "".join(f"<li>{x[lang]}</li>" for x in b[1]) + f"</{b[0]}>")
            elif b[0] == "gen":
                body.append(gen(b[1], lang))
        body.append("</section>")
    return f'<nav class="toc"><b>{UI["toc"][lang]}</b>{"".join(toc)}</nav>' + "".join(body)


def page():
    emu = ("https://joakimeriksson.github.io/fm1-emu/?package=https%3A%2F%2Fg0rst.github.io%2Fro-MINImal%2F"
           "rominimal.fwsc&amp;name=ro%3AMINImal")
    arts = []
    for l in LANGS:
        arts.append(f'''<article id="m-{l}" lang="{l}"{"" if l == "de" else " hidden"}>
<header class="scope">
  <svg class="wave" viewBox="0 0 400 110" preserveAspectRatio="none" aria-hidden="true"><path d="M0 55 L20 20 L20 90 L45 30 L48 88 L70 18 L72 92 L100 26 L101 84 L120 22 L124 90 L150 30 L151 80 L170 16 L174 94 L200 28 L202 86 L222 20 L225 90 L250 34 L251 82 L270 18 L274 94 L300 26 L302 88 L320 22 L324 90 L350 30 L351 84 L372 18 L375 92 L400 40"/></svg>
  <h1>NEUR<span class="z">0</span>FUNK</h1>
  <p class="sub">{UI["sub"][l]}</p>
  <a class="emu" href="{emu}">{UI["emu"][l]}</a>
</header>
{render(l)}
<p class="greet">{UI["greet"][l]}</p>
</article>''')
    return f'''<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>neur0funk – Handbuch · Manual</title>
<!-- written by manual/neur0funk.py from the firmware's code: do not edit by hand -->
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=Major+Mono+Display&family=Share+Tech+Mono&display=swap">
<style>{CSS}</style>
</head>
<body>
<div class="wrap">
<div class="top"><span>ro:MINImal · neur0funk · {F["date"]} · build {F["commit"]}</span>
<nav class="langs"><a href="#de" data-l="de">deutsch</a><a href="#en" data-l="en">english</a></nav></div>
{"".join(arts)}
<footer>{F["date"]} · {F["commit"]} · <a href="https://github.com/g0rst/ro-MINImal">github.com/g0rst/ro-MINImal</a> · MIT</footer>
</div>
<script>
(function () {{
  var langs = ["de", "en"];
  function pick() {{
    var h = location.hash.replace("#", "").split("-")[0];
    if (langs.indexOf(h) >= 0) return h;
    return (navigator.language || "de").slice(0, 2).toLowerCase() === "de" ? "de" : "en";
  }}
  function show() {{
    var l = pick();
    langs.forEach(function (k) {{ document.getElementById("m-" + k).hidden = k !== l; }});
    document.documentElement.lang = l;
    Array.prototype.forEach.call(document.querySelectorAll(".langs a"), function (a) {{
      a.setAttribute("aria-current", a.getAttribute("data-l") === l ? "true" : "false");
    }});
  }}
  window.addEventListener("hashchange", function () {{ var lang = location.hash.indexOf("-") < 0; show(); if (lang) window.scrollTo(0, 0); }});
  show();
}})();
</script>
</body>
</html>
'''


def main():
    out = page()
    dest = ROOT / "docs" / "neur0funk.html"
    dest.write_text(out, encoding="utf-8")
    words = {l: len(re.sub(r"<[^>]+>", " ", render(l)).split()) for l in LANGS}
    print(f"{dest}: {len(out)} bytes; words {words}")


if __name__ == "__main__":
    main()
