#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Big Picture's Wikipedia covers against the real English Wikipedia, before and after 2026-11-29.

Builds tests/steam_wikipedia_driver.cpp twice: with native/steam/steam_nonsteam.cpp as it was at --before (default
3040fb5, search only) and with the working tree's (title lookup with redirects, then the search). For each game in
CASES it makes the requests Big Picture makes, in its order, stopping at the first term that gives a cover, then
downloads that cover and checks it is a JPEG or PNG (what stb_image decodes). Prints a before/after table and
writes it as JSON with --report. Needs network, clang++ and upstream/playden-ps5. The User-Agent is the one the
console sends (kWikimediaUserAgent): no account, no personal data.

Exit status 1 when the new code finds fewer than --min of the games, or any game the old code found.
"""
import argparse, json, pathlib, shutil, subprocess, sys, tempfile, time, urllib.error, urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[1]
# (name Big Picture searches for, program, typed by the user, the article expected)
CASES = [
    ("Grand Theft Auto IV", "E:\\Steam Games\\12210\\GTAIV\\GTAIV.exe", False, "Grand Theft Auto IV"),
    ("GTAIV", "E:\\PC\\GTAIV\\GTAIV.exe", False, "Grand Theft Auto IV"),
    ("GTA IV", "", True, "Grand Theft Auto IV"),
    ("VF3", "E:\\PC\\00 Demo\\VirtuaFighter3\\VF3.exe", False, "Virtua Fighter 3"),
    ("Virtua Fighter 3", "", True, "Virtua Fighter 3"),
    ("Half-Life 2", "E:\\PC\\Half-Life 2\\hl2.exe", False, "Half-Life 2"),
    ("Portal", "E:\\PC\\Portal\\portal.exe", False, "Portal (video game)"),
    ("Left 4 Dead 2", "E:\\PC\\Left 4 Dead 2\\left4dead2.exe", False, "Left 4 Dead 2"),
    ("Prince of Persia: The Sands of Time", "E:\\PC\\PoP\\POP.exe", False, "Prince of Persia: The Sands of Time"),
    ("Prince of Persia - The Sands of Time", "", True, "Prince of Persia: The Sands of Time"),
    ("Need for Speed\u2122 Underground 2", "E:\\PC\\NFSU2\\speed2.exe", False, "Need for Speed: Underground 2"),
    ("Grand Theft Auto: San Andreas", "E:\\PC\\GTA San Andreas\\gta_sa.exe", False, "Grand Theft Auto: San Andreas"),
    ("GTA San Andreas", "", True, "Grand Theft Auto: San Andreas"),
    ("Max Payne 2: The Fall of Max Payne", "E:\\PC\\Max Payne 2\\MaxPayne2.exe", False, "Max Payne 2: The Fall of Max Payne"),
    ("Max Payne", "E:\\PC\\Max Payne\\maxpayne.exe", False, "Max Payne (video game)"),
    ("Age of Empires II: The Age of Kings", "E:\\PC\\AoE2\\EMPIRES2.EXE", False, "Age of Empires II"),
    ("Command & Conquer: Red Alert 2", "E:\\PC\\RA2\\RA2.exe", False, "Command & Conquer: Red Alert 2"),
    ("Tom Clancy's Splinter Cell: Chaos Theory", "E:\\PC\\SCCT\\system\\splintercell3.exe", False,
     "Tom Clancy's Splinter Cell: Chaos Theory"),
    ("The Elder Scrolls III: Morrowind", "E:\\PC\\Morrowind\\Morrowind.exe", False, "The Elder Scrolls III: Morrowind"),
    ("Final Fantasy VII", "E:\\PC\\FF7\\ff7.exe", False, "Final Fantasy VII"),
    ("Street Fighter IV", "E:\\PC\\SFIV\\SF4.exe", False, "Street Fighter IV"),
    ("Mafia II", "E:\\PC\\Mafia II\\pc\\mafia2.exe", False, "Mafia II"),
    ("Heroes of Might and Magic III", "E:\\PC\\HoMM3\\Heroes3.exe", False, "Heroes of Might and Magic III"),
    ("Diablo II", "E:\\PC\\Diablo II\\Diablo II.exe", False, "Diablo II"),
    ("Doom", "E:\\PC\\Doom\\doom.exe", True, None),  # several games are "Doom": any of their articles
    ("Quake III Arena", "E:\\PC\\Quake3\\quake3.exe", False, "Quake III Arena"),
    ("Unreal Tournament 2004", "E:\\PC\\UT2004\\System\\UT2004.exe", False, "Unreal Tournament 2004"),
    ("Hitman: Blood Money", "E:\\PC\\Hitman BM\\HitmanBloodMoney.exe", False, "Hitman: Blood Money"),
    ("BioShock", "E:\\PC\\BioShock\\Builds\\Release\\Bioshock.exe", False, "BioShock"),
    ("Crysis", "E:\\PC\\Crysis\\Bin32\\Crysis.exe", False, "Crysis (video game)"),
    ("Far Cry", "E:\\PC\\Far Cry\\Bin32\\FarCry.exe", False, "Far Cry (video game)"),
    ("Assassin's Creed II", "E:\\PC\\AC2\\AssassinsCreedIIGame.exe", False, "Assassin's Creed II"),
    ("Resident Evil 4", "E:\\PC\\RE4\\bio4.exe", False, "Resident Evil 4"),
    ("Silent Hill 2", "E:\\PC\\Silent Hill 2\\sh2pc.exe", False, "Silent Hill 2"),
    ("Rayman 2: The Great Escape", "E:\\PC\\Rayman2\\Rayman2.exe", False, "Rayman 2: The Great Escape"),
    ("Warcraft III: Reign of Chaos", "E:\\PC\\Warcraft III\\war3.exe", False, "Warcraft III: Reign of Chaos"),
    ("The House of the Dead 2", "E:\\PC\\HOTD2\\hod2.exe", False, "The House of the Dead 2"),
    ("Sega Rally Championship", "E:\\PC\\Sega Rally\\rally.exe", False, "Sega Rally Championship"),
    ("Metal Gear Solid 2: Substance", "E:\\PC\\MGS2\\mgs2_sse.exe", False, "Metal Gear Solid 2: Sons of Liberty"),
    ("Star Wars: Knights of the Old Republic", "E:\\PC\\SWKotOR\\swkotor.exe", False,
     "Star Wars: Knights of the Old Republic (video game)"),
    # an edition: Wikipedia keeps it in the 2004 game's article (the title redirects there)
    ("Fable: The Lost Chapters", "E:\\PC\\Fable\\Fable.exe", False, "Fable (2004 video game)"),
    ("Spore", "E:\\PC\\Spore\\SporeBin\\SporeApp.exe", False, "Spore (2008 video game)"),
    ("Limbo", "E:\\PC\\Limbo\\limbo.exe", False, "Limbo (video game)"),
    ("Cuphead", "E:\\PC\\Cuphead\\Cuphead.exe", False, "Cuphead"),
]


def build(work, source_dir, name, new):
    out = work / name
    command = ['clang++', '-std=c++17', '-DSTEAM_HOST', '-O1', '-Wall', '-Wno-unused-function',
               '-I' + str(source_dir), '-I' + str(work / 'playden/src'),
               str(ROOT / 'tests/steam_wikipedia_driver.cpp'), str(source_dir / 'steam_nonsteam.cpp'),
               str(work / 'playden/src/steam/backend/json.cpp'), '-o', str(out)]
    if new:
        command.insert(3, '-DWIKIPEDIA_TITLES')
    subprocess.run(command, check=True)
    return out


def fetch(url, agent, cache, stats):
    if url in cache:
        return cache[url]
    for attempt in range(4):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': agent}), timeout=30) as r:
                result = (r.status, r.read())
                break
        except urllib.error.HTTPError as e:
            result = (e.code, e.read())
            if e.code != 429:
                break
            time.sleep(2 + 3 * attempt)
        except Exception:
            result = (0, b'')
    stats['requests'] += 1
    cache[url] = result
    time.sleep(0.5)  # gentle on the API
    return result


def run(driver, case, agent, work, cache, stats):
    name, program, named, _ = case
    plan = subprocess.run([str(driver), 'plan', name, program, '1' if named else '0'], capture_output=True, text=True,
                          check=True).stdout.splitlines()
    requests = 0
    term_found = None
    for line in plan:
        term, url = line.split('\t', 1)
        if term_found is not None and term != term_found:
            break
        requests += 1
        status, body = fetch(url, agent, cache, stats)
        if status != 200:
            continue
        reply = work / 'reply.json'
        reply.write_bytes(body)
        covers = subprocess.run([str(driver), 'parse', name, program, '1' if named else '0', term, str(reply)],
                                capture_output=True, text=True, check=True).stdout.splitlines()
        if covers:
            title, image, width, height = covers[0].split('\t')
            status, data = fetch(image, agent, cache, stats)
            kind = 'jpeg' if data[:3] == b'\xff\xd8\xff' else 'png' if data[:8] == b'\x89PNG\r\n\x1a\n' else 'other'
            return {'title': title, 'image': image, 'image_status': status, 'image_kind': kind, 'bytes': len(data),
                    'term': term, 'requests': requests}
    return {'title': None, 'requests': requests}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--before', default='3040fb5')
    parser.add_argument('--before-dir', help='steam_nonsteam.cpp/.h as they were at --before (instead of git show)')
    parser.add_argument('--min', type=int, default=len(CASES) - 3)
    parser.add_argument('--report')
    args = parser.parse_args()
    agent = None
    for line in (ROOT / 'native/steam/steam_nonsteam.h').read_text(encoding='utf-8').splitlines():
        if 'kWikimediaUserAgent[]' in line:
            agent = line.split('"')[1]
    if not agent:
        raise SystemExit('no kWikimediaUserAgent')
    with tempfile.TemporaryDirectory(prefix='orbisdesk-wiki-') as temp:
        work = pathlib.Path(temp)
        shutil.copytree(ROOT / 'upstream/playden-ps5/src', work / 'playden/src')
        for patch in sorted((ROOT / 'native/steam/patches').glob('*.patch')):
            subprocess.run(['patch', '--fuzz=0', '-s', '-p1', '-i', str(patch)], cwd=work / 'playden', check=True)
        old_dir = work / 'old'
        old_dir.mkdir()
        for name in ('steam_nonsteam.cpp', 'steam_nonsteam.h'):
            if args.before_dir:  # a git worktree made on Windows is not readable from WSL's git
                text = (pathlib.Path(args.before_dir) / name).read_bytes()
            else:
                text = subprocess.run(['git', 'show', f'{args.before}:native/steam/{name}'], cwd=ROOT,
                                      capture_output=True, check=True).stdout
            (old_dir / name).write_bytes(text)
        old = build(work, old_dir, 'old-driver', False)
        new = build(work, ROOT / 'native/steam', 'new-driver', True)
        cache, rows = {}, []
        stats = {'requests': 0}
        for case in CASES:
            before = run(old, case, agent, work, cache, stats)
            after = run(new, case, agent, work, cache, stats)
            rows.append({'name': case[0], 'program': case[1], 'named': case[2], 'expected': case[3],
                         'before': before, 'after': after})
    def ok(result, expected):
        return (result['title'] is not None and (expected is None or result['title'] == expected) and
                result.get('image_status') == 200 and result.get('image_kind') in ('jpeg', 'png'))
    width = max(len(r['name']) for r in rows)
    print(f"{'game':<{width}}  {'before':<44}  after")
    for r in rows:
        b, a = r['before'], r['after']
        def cell(x):
            if x['title'] is None:
                return f"NOT FOUND ({x['requests']} req)"
            mark = '' if ok(x, r['expected']) else ' [WRONG/UNREADABLE]'
            return f"{x['title']} ({x.get('image_kind')}, {x['requests']} req){mark}"
        print(f"{r['name']:<{width}}  {cell(b):<44}  {cell(a)}")
    found_before = sum(ok(r['before'], r['expected']) for r in rows)
    found_after = sum(ok(r['after'], r['expected']) for r in rows)
    lost = [r['name'] for r in rows if ok(r['before'], r['expected']) and not ok(r['after'], r['expected'])]
    print(f"\nbefore: {found_before}/{len(rows)}  after: {found_after}/{len(rows)}  lost: {lost}  "
          f"requests: {stats['requests']}  user-agent: {agent}")
    if args.report:
        pathlib.Path(args.report).write_text(json.dumps({'before': args.before, 'user_agent': agent, 'rows': rows,
                                                         'found_before': found_before, 'found_after': found_after},
                                                        indent=1), encoding='utf-8')
    return 1 if found_after < args.min or lost else 0


if __name__ == '__main__':
    sys.exit(main())
