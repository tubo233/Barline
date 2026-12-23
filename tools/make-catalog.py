#!/usr/bin/env python3
"""Generates resources/catalog.json: free instruments that Barline can download file by file.

Every entry is pinned to a commit and lists each file with its size and Git blob hash, so that downloads can be verified.
Run it only to change the selection:  python tools/make-catalog.py [cache directory] [proxy]
"""
import concurrent.futures as cf
import json
import os
import posixpath
import re
import sys
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CACHE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, ".cache", "catalog")
PROXY = {"http": sys.argv[2], "https": sys.argv[2]} if len(sys.argv) > 2 else None
net = urllib.request.build_opener(*([urllib.request.ProxyHandler(PROXY)] if PROXY else []))
net.addheaders = [("User-Agent", "Barline-catalog")]

SOURCES = {
    "vsco": dict(repo="sgossner/VSCO-2-CE", commit="6dd651d55dde97fd4028699be9d4481f26917891", name="VSCO 2 Community Edition",
                 author="Versilian Studios / Sam Gossner", license="CC0 1.0", licenseUrl="https://creativecommons.org/publicdomain/zero/1.0/",
                 terms="公有领域，可任意使用，不要求署名。", page="https://github.com/sgossner/VSCO-2-CE", keep=["README.md", "LICENSE"]),
    "vcsl": dict(repo="sgossner/VCSL", commit="dfcf4a4918771eee884b96ad4493de82ef84daf6", name="Versilian Community Sample Library",
                 author="Versilian Studios", license="CC0 1.0", licenseUrl="https://creativecommons.org/publicdomain/zero/1.0/",
                 terms="公有领域，可任意使用，不要求署名。", page="https://github.com/sgossner/VCSL", keep=["README.md", "LICENSE"]),
    "sso": dict(repo="peastman/sso", commit="825e240ee518103e11903c49f42983914ed713cc", name="Sonatina Symphonic Orchestra",
                author="Mattias Westlund；SFZ：Peter Eastman", license="CC Sampling Plus 1.0", licenseUrl="https://creativecommons.org/licenses/sampling+/1.0/",
                terms="可用于自己的音乐，包括商业作品；要署名，不能用于给别的产品做广告。", page="https://github.com/peastman/sso", keep=["README.md", "LICENSE"]),
    "salamander": dict(repo="sfzinstruments/SalamanderGrandPiano", commit="3382bf9496bba2486f5ab0de55a264d1dfc38404", name="Salamander Grand Piano",
                       author="Alexander Holm", license="CC BY 3.0", licenseUrl="https://creativecommons.org/licenses/by/3.0/",
                       terms="可任意使用，包括商业作品；发布作品时要署名作者。", page="https://github.com/sfzinstruments/SalamanderGrandPiano", keep=["README.md", "LICENSE"]),
}

A, C = "Aerophones/", "Chordophones/"
I, M = "Idiophones/Struck Idiophones/", "Membranophones/Struck Membranophones/"
N = "Sonatina Symphonic Orchestra/"
W, S, B = N + "Woodwinds - Notation/", N + "Strings - Notation/", N + "Brass - Notation/"


def four(p, *names):
    zh = {"Sustain": "长音", "Sustain (looped)": "长音", "Legato": "连奏", "Marcato": "重音", "Staccato": "短音",
          "Spiccato": "跳弓", "Pizzicato": "拨弦", "Tremolo": "震音", "Harmonics": "泛音", "Col Legno": "击弓"}
    return [(zh[n], f"{p} {n}.sfz") for n in names]


# (source, id, name, english name, family, [(articulation, sfz path)])
PACKS = [
    ("salamander", "piano-salamander", "三角钢琴（雅马哈 C5，精细）", "Salamander Grand Piano", "keys", [("钢琴", "Salamander Grand Piano V3.sfz")]),
    ("vsco", "piano-upright", "立式钢琴", "Upright Piano", "keys", [("钢琴", "UprightPiano.sfz")]),
    ("vcsl", "piano-steinway", "三角钢琴（施坦威 B）", "Steinway B Grand Piano", "keys", [("钢琴", C + "Zithers/Grand Piano, Steinway B.sfz")]),
    ("vcsl", "harpsichord-english", "羽管键琴", "English Harpsichord", "keys", [("正常", C + "Zithers/Harpsichord, English - Normal.sfz"), ("琉特", C + "Zithers/Harpsichord, English - Lute.sfz")]),
    ("sso", "celesta", "钢片琴", "Celesta", "keys", [("正常", N + "Percussion/Celeste.sfz")]),
    ("vsco", "organ-pipe", "管风琴", "Pipe Organ", "keys", [("弱", "OrganQuiet.sfz"), ("强", "OrganLoud.sfz")]),
    ("sso", "violins", "小提琴组", "Violin Section", "strings", four(S + "1st Violins", "Sustain", "Staccato", "Marcato", "Pizzicato", "Tremolo")),
    ("sso", "violas", "中提琴组", "Viola Section", "strings", four(S + "Violas", "Sustain", "Staccato", "Marcato", "Pizzicato", "Tremolo")),
    ("sso", "celli", "大提琴组", "Cello Section", "strings", four(S + "Celli", "Sustain", "Staccato", "Marcato", "Pizzicato", "Tremolo")),
    ("sso", "basses", "低音提琴组", "Double Bass Section", "strings", four(S + "Basses", "Sustain", "Staccato", "Marcato", "Pizzicato", "Tremolo")),
    ("sso", "violin-solo", "小提琴独奏", "Solo Violin", "strings", four(S + "Violin Solo 2", "Sustain", "Legato", "Staccato", "Spiccato", "Pizzicato", "Tremolo")),
    ("sso", "viola-solo", "中提琴独奏", "Solo Viola", "strings", four(S + "Viola Solo", "Sustain", "Staccato", "Pizzicato")),
    ("sso", "cello-solo", "大提琴独奏", "Solo Cello", "strings", four(S + "Cello Solo", "Sustain", "Staccato", "Pizzicato")),
    ("vsco", "violin-solo-vsco", "小提琴独奏（VSCO）", "Solo Violin (VSCO)", "strings", [("长音", "SViolinVib.sfz"), ("跳弓", "SViolinSpic.sfz"), ("拨弦", "SViolinPizz.sfz"), ("震音", "SViolinTrem.sfz")]),
    ("vsco", "contrabass-solo", "低音提琴独奏", "Solo Contrabass", "bass", [("长音", "ContrabassSusVB.sfz"), ("跳弓", "ContrabassSpic.sfz"), ("拨弦", "ContrabassPizz.sfz")]),
    ("sso", "flute", "长笛", "Flute", "winds", four(W + "Flute Solo 1", "Sustain (looped)", "Staccato")),
    ("sso", "piccolo", "短笛", "Piccolo", "winds", four(W + "Piccolo Solo", "Sustain (looped)", "Staccato")),
    ("sso", "alto-flute", "中音长笛", "Alto Flute", "winds", four(W + "Alto Flute Solo", "Sustain (looped)", "Staccato")),
    ("sso", "oboe", "双簧管", "Oboe", "winds", four(W + "Oboe Solo", "Sustain (looped)", "Staccato")),
    ("sso", "cor-anglais", "英国管", "Cor Anglais", "winds", four(W + "Cor Anglais Solo", "Sustain (looped)", "Staccato")),
    ("sso", "clarinet", "单簧管", "Clarinet", "winds", four(W + "Clarinet Solo", "Sustain (looped)", "Staccato")),
    ("sso", "bass-clarinet", "低音单簧管", "Bass Clarinet", "winds", four(W + "Bass Clarinet Solo", "Sustain (looped)", "Staccato")),
    ("sso", "bassoon", "巴松", "Bassoon", "winds", four(W + "Bassoon Solo", "Sustain (looped)", "Staccato")),
    ("vcsl", "tenor-sax", "次中音萨克斯", "Tenor Saxophone", "winds", [("揉音", A + "Reed Aerophones/Tenor Saxophone - Vibrato.sfz"), ("直音", A + "Reed Aerophones/Tenor Saxophone - Non-Vibrato.sfz"), ("短音", A + "Reed Aerophones/Tenor Saxophone - Staccato.sfz")]),
    ("vcsl", "recorder-soprano", "高音竖笛", "Soprano Recorder", "winds", [("长音", A + "Edge-blown Aerophones/Baroque Soprano Recorder - Sustain.sfz"), ("短音", A + "Edge-blown Aerophones/Baroque Soprano Recorder - Staccato.sfz")]),
    ("vcsl", "recorder-alto", "中音竖笛", "Alto Recorder", "winds", [("长音", A + "Edge-blown Aerophones/Baroque Alto Recorder - Sustain.sfz"), ("揉音", A + "Edge-blown Aerophones/Baroque Alto Recorder - SusVib.sfz"), ("短音", A + "Edge-blown Aerophones/Baroque Alto Recorder - Staccato.sfz")]),
    ("vcsl", "ocarina", "陶笛", "Ocarina", "winds", [("长音", A + "Edge-blown Aerophones/Ocarina, Typical - Sus.sfz"), ("揉音", A + "Edge-blown Aerophones/Ocarina, Typical - SusVib.sfz")]),
    ("vcsl", "harmonica", "口琴（C 调）", "Harmonica in C", "winds", [("正常", A + "Free Aerophones/Harmonica-Hohner-Special20-C - Normal.sfz"), ("揉音", A + "Free Aerophones/Harmonica-Hohner-Special20-C - Vib.sfz")]),
    ("sso", "horn", "圆号", "French Horn", "brass", four(B + "Horn Solo", "Sustain (looped)", "Marcato", "Staccato")),
    ("sso", "horns", "圆号组", "Horn Section", "brass", four(B + "Horns", "Sustain", "Marcato", "Staccato")),
    ("sso", "trumpet", "小号", "Trumpet", "brass", four(B + "Trumpet Solo", "Sustain (looped)", "Marcato", "Staccato")),
    ("sso", "trombone", "长号", "Tenor Trombone", "brass", four(B + "Tenor Trombone Solo", "Sustain (looped)", "Marcato", "Staccato")),
    ("sso", "tuba", "大号", "Tuba", "brass", four(B + "Tuba", "Sustain (looped)", "Marcato", "Staccato")),
    ("vcsl", "dan-tranh", "越南筝（音色接近古筝）", "Dan Tranh", "plucked", [("正常", C + "Zithers/Dan Tranh - Normal.sfz"), ("颤音", C + "Zithers/Dan Tranh - Vibrato.sfz"), ("摇指", C + "Zithers/Dan Tranh - Tremolo.sfz"), ("刮奏", C + "Zithers/Dan Tranh - Gliss.sfz")]),
    ("vcsl", "harp-concert", "竖琴", "Concert Harp", "plucked", [("正常", C + "Composite Chordophones/Concert Harp.sfz")]),
    ("vcsl", "harp-folk", "民间竖琴", "Folk Harp", "plucked", [("正常", C + "Composite Chordophones/Folk Harp.sfz")]),
    ("vcsl", "kalimba", "拇指琴", "Kalimba", "plucked", [("正常", "Idiophones/Plucked Idiophones/Kalimba, Kenya.sfz")]),
    ("sso", "choir", "混声合唱", "Mixed Chorus", "voice", [("长音", N + "Chorus - Notation/Mixed Chorus.sfz")]),
    ("vsco", "marimba", "马林巴", "Marimba", "drums", [("正常", "Marimba.sfz")]),
    ("vcsl", "vibraphone", "颤音琴", "Vibraphone", "drums", [("软槌", I + "Vibraphone - Soft Mallets.sfz"), ("硬槌", I + "Vibraphone - Hard Mallets.sfz"), ("弓奏", I + "Vibraphone - Bowed.sfz")]),
    ("vsco", "glockenspiel", "钟琴", "Glockenspiel", "drums", [("正常", "Glockenspiel.sfz")]),
    ("vsco", "xylophone", "木琴", "Xylophone", "drums", [("正常", "Xylophone.sfz")]),
    ("vsco", "tubular-bells", "管钟", "Tubular Bells", "drums", [("正常", "TubularBells.sfz")]),
    ("vsco", "timpani", "定音鼓", "Timpani", "drums", [("单击", "Timpani.sfz"), ("滚奏", "TimpaniRolls.sfz")]),
    ("vsco", "percussion-gm", "管弦乐打击乐组", "Orchestral Percussion (GM layout)", "drums", [("打击", "GM-StylePerc.sfz")]),
    ("vcsl", "gong", "大锣", "Gong", "drums", [("打击", I + "Gong 1.sfz")]),
    ("vcsl", "bongos", "邦戈鼓", "Bongos", "drums", [("打击", M + "Bongos.sfz")]),
    ("vcsl", "conga", "康加鼓", "Conga", "drums", [("打击", M + "Conga.sfz")]),
    ("vcsl", "darbuka", "达布卡鼓", "Darbuka", "drums", [("打击", M + "Darbuka.sfz")]),
    ("vcsl", "cajon", "卡洪鼓", "Cajon", "drums", [("打击", I + "Cajon.sfz")]),
]

SOUNDFONTS = [
    dict(id="musescore-general", name="MuseScore General（全套通用音色）", englishName="MuseScore General", family="other", kind="soundfont",
         author="S. Christian Collins 等", license="MIT", licenseUrl="https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/MuseScore_General_License.md",
         terms="可任意使用和再分发，保留许可声明。", page="https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/",
         files=[dict(url="https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/MuseScore_General.sf3", path="MuseScore_General.sf3", size=39900972),
                dict(url="https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/MuseScore_General_License.md", path="MuseScore_General_License.md", size=0)],
         open=[dict(articulation="", path="MuseScore_General.sf3")]),
    dict(id="generaluser-gs", name="GeneralUser GS（全套通用音色）", englishName="GeneralUser GS", family="other", kind="soundfont",
         author="S. Christian Collins", license="GeneralUser GS License 2.0", licenseUrl="https://raw.githubusercontent.com/mrbumpy409/GeneralUser-GS/684543d5e5efaef08d02be50dcda8d552478fa60/documentation/LICENSE.txt",
         terms="可用于自己的音乐，包括商业作品。", page="https://github.com/mrbumpy409/GeneralUser-GS",
         repo="mrbumpy409/GeneralUser-GS", commit="684543d5e5efaef08d02be50dcda8d552478fa60",
         files=[dict(path="GeneralUser-GS.sf2", size=32319396, sha1="298b552d2e9d1307e03e5c5c99d2c046aaed9ec3"),
                dict(path="documentation/LICENSE.txt", size=2317, sha1="f8fc9c58d7574f2b0ce6cea86ff49192540bcc33")],
         open=[dict(articulation="", path="GeneralUser-GS.sf2")]),
]


def fetch(url, path):
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with net.open(url, timeout=50) as f:
            data = f.read()
        with open(path, "wb") as f:
            f.write(data)
    with open(path, "rb") as f:
        return f.read()


def tree(src):
    s = SOURCES[src]
    data = json.loads(fetch(f"https://api.github.com/repos/{s['repo']}/git/trees/{s['commit']}?recursive=1", f"{CACHE}/{src}.tree.json"))
    assert not data["truncated"]
    return {e["path"]: e for e in data["tree"] if e["type"] == "blob"}


def text(src, path):
    s = SOURCES[src]
    return fetch(f"https://raw.githubusercontent.com/{s['repo']}/{s['commit']}/{urllib.parse.quote(path)}",
                 f"{CACHE}/{src}/{re.sub(r'[^A-Za-z0-9_.-]', '_', path)}").decode("utf-8", "replace")


def references(src, root, files):
    """All repository files that an SFZ needs. Paths in included files are relative to the including (root) file."""
    base, needed, missing, defines = posixpath.dirname(root), {root}, [], {}
    lower = {p.lower(): p for p in files}

    def resolve(p):
        q = posixpath.normpath(posixpath.join(base, p.replace("\\", "/")))
        return files.get(q) and q or lower.get(q.lower())

    def walk(path, state):
        body = re.sub(r"//[^\n]*", "", text(src, path))
        for m in re.finditer(r'#define\s+(\$\w+)\s+(\S+)|#include\s+"([^"]+)"|\bdefault_path=([^\r\n]*?)(?=\s+\w+=|\s*[\r\n<]|$)|\bsample=([^\r\n]*?)(?=\s+[\w$]+=|\s*[\r\n<]|$)', body):
            name, value, inc, default, sample = m.groups()
            if name:
                defines[name] = value
                continue
            item = inc or default or sample or ""
            for k in sorted(defines, key=len, reverse=True):
                item = item.replace(k, defines[k])
            if inc:
                q = resolve(item)
                if q is None:
                    missing.append(item)
                else:
                    needed.add(q)
                    walk(q, state)
            elif default is not None:
                state["path"] = item.strip()
            elif item and not item.startswith("*"):
                q = resolve(state["path"] + item.strip())
                needed.add(q) if q else missing.append(state["path"] + item.strip())

    walk(root, {"path": ""})
    return needed, missing


def main():
    trees = {s: tree(s) for s in SOURCES}
    with cf.ThreadPoolExecutor(8) as ex:
        list(ex.map(lambda x: text(*x), {(p[0], a[1]) for p in PACKS for a in p[5]}))
    out, problems = [], []
    for src, ident, name, english, family, arts in PACKS:
        s, files = SOURCES[src], trees[src]
        need = set()
        for art, path in arts:
            got, missing = references(src, path, files)
            need |= got
            problems += [f"{ident}: {path}: {m}" for m in missing]
        need |= {k for k in s["keep"] if k in files}
        entry = {k: s[k] for k in ("repo", "commit", "author", "license", "licenseUrl", "terms", "page")}
        entry.update(id=ident, name=name, englishName=english, family=family, kind="sfz", collection=s["name"],
                     open=[dict(articulation=a, path=p) for a, p in arts],
                     files=[dict(path=p, size=files[p]["size"], sha1=files[p]["sha"]) for p in sorted(need)])
        out.append(entry)
    for f in SOUNDFONTS:
        out.insert(0, dict(f))
    for e in out:
        e["totalSize"] = sum(f["size"] for f in e["files"])
        print(f"{e['id']:22}{e['totalSize'] / 1048576:8.1f} MB {len(e['files']):5} files  {e['license']}")
    with open(os.path.join(ROOT, "resources", "catalog.json"), "w", encoding="utf-8", newline="\n") as f:
        f.write('{"version":1,"packs":[\n' + ",\n".join(json.dumps(e, ensure_ascii=False, separators=(",", ":")) for e in out) + "\n]}\n")
    print(len(out), "packs;", len(problems), "missing files")
    print("\n".join(problems[:40]))


main()
