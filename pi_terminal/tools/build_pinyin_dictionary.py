#!/usr/bin/env python3
"""Build a tone-free, ranked phrase table from bundled Rime/PyPinyin/jieba data.

Output columns: full pinyin code, word, weight, per-syllable initial string
("今天" -> jt). Pinyin comes from PyPinyin's per-syllable data first, then from
pinyin_simp.dict.yaml's own phrase rows, then from its character readings; a
word without phrase-row data is only taken when every character has a single
reading, or it appears in the manual override table below.
"""
from __future__ import annotations

import json
import math
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT.parent / "resources/pinyin"
PHRASES = ASSETS / "phrases_dict.json"
CHARACTERS = ASSETS / "pinyin_simp.dict.yaml"
JIEBA = ASSETS / "jieba-dict.txt"
OUTPUT = ASSETS / "phrases.tsv"
LIMIT_PER_PINYIN = 24
JIEBA_MIN_FREQUENCY = 100

tone_mapping = {}
for source, replacement in (("āáǎà", "a"), ("ēéěè", "e"), ("īíǐì", "i"),
                            ("ōóǒò", "o"), ("ūúǔù", "u"), ("ǖǘǚǜü", "v"),
                            ("ńňǹ", "n"), ("ḿ", "m")):
    tone_mapping.update({char: replacement for char in source})
tone_map = str.maketrans(tone_mapping)

# 多音字覆盖表：逐音节指定读音，仅用于 jieba 词（PyPinyin 自带逐音节数据，优先）。
# 词不在表内又含多读音字时整词跳过，宁缺勿错。读音在下方按 yaml 校验。
READING_OVERRIDES = {
    "银行": ("yin", "hang"),
    "音乐": ("yin", "yue"),
    "长安": ("chang", "an"),
    "重庆": ("chong", "qing"),
    "行业": ("hang", "ye"),
    "行为": ("xing", "wei"),
    "重新": ("chong", "xin"),
    "重要": ("zhong", "yao"),
    "成长": ("cheng", "zhang"),
    "长大": ("zhang", "da"),
    "长度": ("chang", "du"),
    "校长": ("xiao", "zhang"),
    "重量": ("zhong", "liang"),
    "献血": ("xian", "xue"),
    "角色": ("jue", "se"),
    "快乐": ("kuai", "le"),
    "乐器": ("yue", "qi"),
    "方便": ("fang", "bian"),
    "便宜": ("pian", "yi"),
    "还有": ("hai", "you"),
    "归还": ("gui", "huan"),
    "觉得": ("jue", "de"),
    "睡觉": ("shui", "jiao"),
    "重复": ("chong", "fu"),
    "空调": ("kong", "tiao"),
    "调查": ("diao", "cha"),
    "调整": ("tiao", "zheng"),
}

# 字 -> {读音: 最高权重}；词 -> {逐音节读音: 最高权重}。
# yaml 同时含单字行和多音节词行（如「银行 yin hang 21172」），词行给出逐音节数据，
# 比「字→最高频读音」可靠得多，所以优先用它，单字行只用于没有词行的词。
character_readings: dict[str, dict[str, int]] = {}
phrase_readings: dict[str, dict[tuple[str, ...], int]] = {}
for line in CHARACTERS.read_text(encoding="utf-8").splitlines():
    fields = line.split("\t")
    if len(fields) < 3:
        continue
    try:
        frequency = int(fields[2])
    except ValueError:
        continue
    if re.fullmatch(r"[a-zv]+", fields[1]):
        readings = character_readings.setdefault(fields[0], {})
        readings[fields[1]] = max(readings.get(fields[1], 0), frequency)
    elif re.fullmatch(r"[a-zv]+( [a-zv]+)+", fields[1]) and len(fields[1].split()) == len(fields[0]):
        syllables = tuple(fields[1].split())
        rows = phrase_readings.setdefault(fields[0], {})
        rows[syllables] = max(rows.get(syllables, 0), frequency)
character_frequency = {char: max(readings.values()) for char, readings in character_readings.items()}

for word, syllables in READING_OVERRIDES.items():
    assert len(syllables) == len(word), f"overrides: {word} 音节数不匹配"
    for char, syllable in zip(word, syllables):
        assert syllable in character_readings.get(char, {}), f"overrides: {word} 的 {syllable} 不是 {char} 的读音"


def is_han(word: str) -> bool:
    return len(word) >= 2 and all("\u3400" <= char <= "\u9fff" for char in word)


def abbr_of(syllables: list[str]) -> str:
    return "".join(syllable[0] for syllable in syllables).translate(tone_map).lower()


def yaml_syllables(word: str) -> list[str] | None:
    override = READING_OVERRIDES.get(word)
    if override:
        return list(override)
    rows = phrase_readings.get(word)
    if rows:
        return list(max(rows.items(), key=lambda item: (item[1], item[0]))[0])
    syllables = []
    for char in word:
        readings = character_readings.get(char)
        if not readings or len(readings) > 1:
            return None
        syllables.append(next(iter(readings)))
    return syllables


# code -> {word: [weight, abbr]}
ranked: dict[str, dict[str, list]] = {}
word_code: dict[str, str] = {}
jieba_words: set[str] = set()
for word, syllables in json.loads(PHRASES.read_text(encoding="utf-8")).items():
    readings = [reading[0] for reading in syllables if reading]
    if not is_han(word):
        continue
    # 覆盖表优先于 PyPinyin：手工读音才是权威（例如 献血 的 PyPinyin 数据是 xiě）。
    readings = list(READING_OVERRIDES.get(word, readings))
    pinyin = "".join(readings).translate(tone_map).lower()
    if not pinyin or len(pinyin) > 24 or not re.fullmatch(r"[a-zv]+", pinyin):
        continue
    # Frequency-ranked character evidence plus a lexical-entry bonus keeps
    # real dictionary phrases ahead of arbitrary homophone combinations.
    weight = 500 + round(sum(math.log1p(character_frequency.get(char, 1)) * 100
                             for char in word))
    abbr = abbr_of(readings) if len(readings) == len(word) else ""
    ranked.setdefault(pinyin, {})[word] = [weight, abbr]
    word_code[word] = pinyin

jieba_total = jieba_included = skipped_polyphone = skipped_unknown = skipped_long = 0
for line in JIEBA.read_text(encoding="utf-8").splitlines():
    fields = line.split(" ")
    if len(fields) < 2:
        continue
    word = fields[0]
    try:
        frequency = int(fields[1])
    except ValueError:
        continue
    if frequency < JIEBA_MIN_FREQUENCY or not is_han(word):
        continue
    jieba_total += 1
    # PyPinyin 词沿用其逐音节读音，权重换成 jieba 频次。
    code = word_code.get(word)
    if code is not None:
        ranked[code][word][0] = frequency
        jieba_words.add(word)
        jieba_included += 1
        continue
    syllables = yaml_syllables(word)
    if syllables is None:
        if any(len(character_readings.get(char, ())) > 1 for char in word):
            skipped_polyphone += 1
        else:
            skipped_unknown += 1
        continue
    code = "".join(syllables)
    if len(code) > 24:
        skipped_long += 1
        continue
    ranked.setdefault(code, {})[word] = [frequency, abbr_of(syllables)]
    jieba_words.add(word)
    jieba_included += 1

total = abbr_rows = jieba_written = 0
with OUTPUT.open("w", encoding="utf-8", newline="\n") as stream:
    for pinyin in sorted(ranked):
        candidates = sorted(ranked[pinyin].items(), key=lambda item: (-item[1][0], item[0]))
        for word, (weight, abbr) in candidates[:LIMIT_PER_PINYIN]:
            stream.write(f"{pinyin}\t{word}\t{weight}\t{abbr}\n")
            total += 1
            abbr_rows += bool(abbr)
            jieba_written += word in jieba_words

print(f"Wrote {total} phrase rows for {len(ranked)} pinyin codes to {OUTPUT}")
print(f"jieba freq>={JIEBA_MIN_FREQUENCY}: {jieba_total} words, {jieba_included} included, "
      f"{jieba_written} written after truncation; skipped {skipped_polyphone} polyphonic, "
      f"{skipped_unknown} without character readings, {skipped_long} over 24 letters")
print(f"size {OUTPUT.stat().st_size} bytes; abbr filled {abbr_rows}/{total} "
      f"({abbr_rows * 100 // max(total, 1)}%)")
