#!/usr/bin/env python3
"""Slims TR-MPC's finished skin without changing what it shows (issue #17: selecting the track dropped audio on a Live III
while MPC built a 37 MB TUI.json). gen_vst runs it on the built skin (vst.json "skin_post"); benja0496-cmd found where the
weight was and measured the effect.

    python3 skin_post.py <skin dir>

1. A popup list is written once per popup widget, and TR-MPC has one widget per faceplate. A list ignores its widget's
   when=, so all of them open stacked and only the topmost can be seen or touched: keep that one.
2. A tab's Q-Link sub-pages each get their own page definition, identical here: point them at one.
3. Many images are the same picture under several names: keep one of each.

Needs Pillow (the skin image gen_vst runs in has it)."""
import hashlib
import json
import os
import re
import sys

from PIL import Image

OPTION = re.compile(r"shPopOpt_\d+_.+_\d+$")


def canon(x):
    return json.dumps(x, sort_keys=True)


def one_list_each(parts):
    """parts without the popup lists that a later (topmost) copy of the same list hides."""
    groups, i = [], 0                     # a list is its panel followed by its options; anything else stands alone
    while i < len(parts):
        j = i + 1
        if parts[i]["componentData"]["type"].startswith("shPopPanel_"):
            while j < len(parts) and OPTION.match(parts[j]["componentData"]["type"]):
                j += 1
        groups.append(parts[i:j])
        i = j

    def identity(g):                      # the same parts, driving the same parameters, shown at the same times
        return canon([(c["componentData"]["type"], c.get("handle remapping"),
                       c["bounds"].get("additionalInvalidatingHandles")) for c in g])

    def is_list(g):
        return g[0]["componentData"]["type"].startswith("shPopPanel_")

    top = {identity(g): n for n, g in enumerate(groups) if is_list(g)}
    return [c for n, g in enumerate(groups) if not is_list(g) or top[identity(g)] == n for c in g]


def swap_images(node, alias):
    if isinstance(node, dict):
        for k, v in node.items():
            if isinstance(v, str) and v in alias:
                node[k] = alias[v]
            else:
                swap_images(v, alias)
    elif isinstance(node, list):
        for v in node:
            swap_images(v, alias)


def main(skin):
    folder = os.path.join(skin, "Plugin Skins")
    folder = folder if os.path.isdir(folder) else skin
    path = os.path.join(folder, "TUI.json")
    with open(path, encoding="utf-8") as f:
        tui = json.load(f)
    page_data = tui["pageData"]
    defs = page_data["componentDefinitions"]
    by_key = {d["key"]: d["value"] for d in defs["localComponentDefinitions"]}
    tabs = page_data["tabs"]
    before = os.path.getsize(path)

    pages = list(dict.fromkeys(t["componentName"] for t in tabs))
    for name in pages:
        by_key[name]["componentsData"] = one_list_each(by_key[name]["componentsData"])

    same = {}
    for t in tabs:
        t["componentName"] = same.setdefault(canon(by_key[t["componentName"]]), t["componentName"])

    used = set()

    def use(key):
        if key in by_key and key not in used:
            used.add(key)
            for c in by_key[key]["componentsData"]:
                use(c["componentData"]["type"])
    for t in tabs:
        use(t["componentName"])
    defs["localComponentDefinitions"] = [d for d in defs["localComponentDefinitions"] if d["key"] in used]

    first, alias = {}, {}
    for name in sorted(set(re.findall(r'"([^"\\/]+\.png)"', json.dumps(tui, ensure_ascii=False)))):
        file = os.path.join(folder, name)
        if os.path.exists(file):
            with Image.open(file) as im:
                pixels = (im.size, hashlib.sha256(im.convert("RGBA").tobytes()).hexdigest())
            if first.setdefault(pixels, name) != name:
                alias[name] = first[pixels]
    swap_images(tui, alias)

    text = json.dumps(tui, separators=(",", ":"), ensure_ascii=False)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    others = ""                           # a duplicate some other file of the skin names stays
    for name in os.listdir(folder):
        if not name.endswith(".png") and name != "TUI.json" and os.path.isfile(os.path.join(folder, name)):
            with open(os.path.join(folder, name), encoding="utf-8", errors="ignore") as f:
                others += f.read()
    for name in alias:
        if name not in others:
            os.remove(os.path.join(folder, name))
    print("skin_post: TUI.json %.1f -> %.1f MB, %d duplicate images merged" % (before / 1e6, len(text.encode()) / 1e6, len(alias)))


if __name__ == "__main__":
    main(sys.argv[1])
