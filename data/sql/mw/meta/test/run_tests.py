#!/usr/bin/env python3
"""Offline tests of gen_meta_sql.py (MW-DEV metagrid chunk 4, M12-writer).  No server, no database.

    python -I run_tests.py

Cases: the real r2 grid (test/real, copied from the M12-import emit), the small fixture (test/fixture_ok), one broken fixture per rule
(built from fixture_ok by a mutation in a temporary folder), the server's notes with and without --strict, determinism, output escaping
(the SQL parsed back), an --out file left untouched on refusal, and a drift check of the tool's registry and the server messages against
the worktree's C++ source.  Prints PASS/FAIL per case; exit status 1 if any case fails.
"""

import ast
import collections
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(os.path.dirname(HERE), 'gen_meta_sql.py')
REAL = os.path.join(HERE, 'real')
OK = os.path.join(HERE, 'fixture_ok')
SRC = os.path.normpath(os.path.join(HERE, '..', '..', '..', '..', '..', 'src', 'server', 'game', 'Entities', 'Player'))

RESULTS = []


def record(name, ok, detail=''):
    RESULTS.append((name, ok))
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, ('  -- ' + detail) if detail else ''))


def run(csv_dir, out=None, strict=False):
    cmd = [sys.executable, '-I', TOOL, csv_dir]
    if out:
        cmd += ['--out', out]
    if strict:
        cmd.append('--strict')
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return p.returncode, p.stdout.decode('utf-8', 'replace')


def sql_body(path):
    with open(path, 'rb') as f:
        return [l for l in f.read().split(b'\n') if not l.startswith(b'--')]


def md5(path):
    with open(path, 'rb') as f:
        return hashlib.md5(f.read()).hexdigest()


# ------------------------------------------------------------------------------------------------ mutations on a copy of fixture_ok
def read(d, name):
    with open(os.path.join(d, name), encoding='utf-8', newline='') as f:
        return f.read()


def write(d, name, text):
    with open(os.path.join(d, name), 'w', encoding='utf-8', newline='') as f:
        f.write(text)


def replace(name, old, new):
    def m(d):
        text = read(d, name)
        assert old in text, (name, old)
        write(d, name, text.replace(old, new, 1))
    return m


def append(name, line):
    def m(d):
        write(d, name, read(d, name) + line + '\n')
    return m


def remove_file(name):
    return lambda d: os.remove(os.path.join(d, name))


def put(name, text):
    return lambda d: write(d, name, text)


def put_bytes(name, data):
    def m(d):
        with open(os.path.join(d, name), 'wb') as f:
            f.write(data)
    return m


def ok_bytes(name):
    with open(os.path.join(OK, name), 'rb') as f:
        return f.read()


def seq(*ms):
    def m(d):
        for x in ms:
            x(d)
    return m


NL = chr(10)
NID = lambda i: append('node_ids.csv', 'extra-%d|Minor|%d|1|' % (i, i))     # a new node also takes an id in the map

# (name, mutation, strict, expected exit, [expected output lines, each exactly as printed])
SERVER = 'Meta Progression grid error: '
NOTE = 'Meta Progression grid: '
TOOLE = 'gen_meta_sql.py error: '
BROKEN = [
    # --- the server's errors (LoadFromDB)
    ('edge shape 3', replace('edges.csv', '1|101|0|0|0', '1|101|3|0|0'), False, 1,
     [SERVER + 'edge (1, 101): shape 3 (0 straight, 1 arc about the origin, 2 arc about cx, cy)']),
    ('edge center on shape 0', replace('edges.csv', '1|101|0|0|0', '1|101|0|5|0'), False, 1,
     [SERVER + 'edge (1, 101): center (5, 0) on shape 0 (only shape 2 has a center)']),
    ('edge center on shape 1', replace('edges.csv', '2|101|1|0|0', '2|101|1|0|-7'), False, 1,
     [SERVER + 'edge (2, 101): center (0, -7) on shape 1 (only shape 2 has a center)']),
    ('edge a >= b', replace('edges.csv', '3|104|0|0|0', '104|3|0|0|0'), False, 1,
     [SERVER + 'edge (104, 3): a must be less than b']),
    ('edge to a missing node', append('edges.csv', '103|999|0|0|0'), False, 1,
     [SERVER + 'edge (103, 999): node 999 does not exist']),
    ('effect on a missing node', append('effects.csv', '999|0|1|1|0'), False, 1,
     [SERVER + 'effect (999, 0): node 999 does not exist']),
    ('node text on a missing node', append('node_text.csv', '999|0|0|orphan line'), False, 1,
     [SERVER + 'node text (999, 0): node 999 does not exist']),
    ('grid row id not 1', put('grid.csv', 'id|version|name\n2|7|fixture small\n'), False, 1,
     [SERVER + "8 nodes but no mw_meta_grid row with id 1 (the grid's version)",
      TOOLE + 'grid.csv: must have exactly one row, with id 1 (has 1 row(s), ids 2)']),
    # --- the server's errors (Validate)
    ('grid row but no nodes', seq(*[put(f, read(OK, f).split('\n')[0] + '\n') for f in
                                    ('nodes.csv', 'edges.csv', 'effects.csv', 'node_text.csv', 'caps.csv', 'groups.csv')],
                                  remove_file('node_ids.csv')), False, 1,
     [SERVER + 'a mw_meta_grid row but no nodes']),
    ('node id 0', seq(append('nodes.csv', '0|1|30|30|0|255|0|1|0|1||Zero|'), append('edges.csv', '0|1|0|0|0'), NID(0)), False, 1,
     [SERVER + 'node 0: id 0 is not a node (0 means none on the wire)']),
    ('start without a role', replace('nodes.csv', '1|0|-100|-100|1|', '1|0|-100|-100|0|'), False, 1,
     [SERVER + 'node 1: a start node (kind 0) needs start_role 1-4, has 0',
      NOTE + 'no start node for role 1: a character of that role has no entry point']),
    ('start with role 5', replace('nodes.csv', '1|0|-100|-100|1|', '1|0|-100|-100|5|'), False, 1,
     [SERVER + 'node 1: a start node (kind 0) needs start_role 1-4, has 5',
      NOTE + 'no start node for role 1: a character of that role has no entry point']),
    ('role on a non-start', replace('nodes.csv', '102|1|-50|0|0|', '102|1|-50|0|2|'), False, 1,
     [SERVER + 'node 102: start_role 2 on a node of kind 1 (only a start node, kind 0, has a role)']),
    ('duplicate cell', replace('nodes.csv', '104|2|50|0|', '104|2|0|-50|'), False, 1,
     [SERVER + 'nodes 101 and 104 are both at (0, -50)']),
    ('unregistered stat (free 21)', replace('effects.csv', '101|0|1|2|0', '101|0|21|2|0'), False, 1,
     [SERVER + 'node 101: stat 21 is not a registered Meta stat (1-77 but 16, 21, 23, 24, 27, 30 and 57-63)',
      NOTE + 'stats used by effects with no mw_meta_stat_text row (the client shows "Meta stat <id> <value>"): 21']),
    ('unregistered stat (retired 16)', replace('effects.csv', '101|0|1|2|0', '101|0|16|2|0'), False, 1,
     [SERVER + 'node 101: stat 16 is not a registered Meta stat (1-77 but 16, 21, 23, 24, 27, 30 and 57-63)',
      NOTE + 'stats used by effects with no mw_meta_stat_text row (the client shows "Meta stat <id> <value>"): 16']),
    ('unregistered stat (128)', replace('effects.csv', '101|0|1|2|0', '101|0|128|2|0'), False, 1,
     [SERVER + 'node 101: stat 128 is not a registered Meta stat (1-77 but 16, 21, 23, 24, 27, 30 and 57-63)',
      NOTE + 'stats used by effects with no mw_meta_stat_text row (the client shows "Meta stat <id> <value>"): 128']),
    ('unknown effect flags', replace('effects.csv', '101|0|1|2|0', '101|0|1|2|2'), False, 1,
     [SERVER + 'node 101: stat 1 has unknown flags 0x02']),
    ('no start node', seq(*[replace('nodes.csv', '%d|0|%s|%d|' % (r, xy, r), '%d|1|%s|0|' % (r, xy))
                            for r, xy in ((1, '-100|-100'), (2, '100|-100'), (3, '100|100'), (4, '-100|100'))]), False, 1,
     [SERVER + 'no start node (kind 0)',
      NOTE + 'no start node for role 1, 2, 3, 4: a character of that role has no entry point']),
    ('unreachable node', seq(append('nodes.csv', '106|1|200|200|0|255|0|1|0|3||Island|'), NID(106)), False, 1,
     [SERVER + '1 nodes are not reachable from any start node: 106']),
    ('unreachable list over 20', seq(*[append('nodes.csv', '%d|1|%d|300|0|255|0|1|0|3||Isle|' % (200 + i, i)) for i in range(23)],
                                     *[NID(200 + i) for i in range(23)]), False, 1,
     [SERVER + '23 nodes are not reachable from any start node: 200, 201, 202, 203, 204, 205, 206, 207, 208, 209, 210, 211, 212, 213, '
      '214, 215, 216, 217, 218, 219 and 3 more']),
    ('bad edge leaves a node unreachable', replace('edges.csv', '3|104|0|0|0\n', '3|999|0|0|0\n'), False, 1,
     [SERVER + 'edge (3, 999): node 999 does not exist']),
    ('stat text for stat 0', append('stat_text.csv', '0|0|255|0|Nothing|{v}'), False, 1,
     [SERVER + 'stat text (0, 0x0000): stat 0 is not a stat']),
    ('cap on an unregistered stat', append('caps.csv', '21|5|'), False, 1,
     [SERVER + 'cap: stat 21 is not a registered Meta stat']),
    ('cap min above max', replace('caps.csv', '7|50|', '7|0.1|0.2'), False, 1,
     [SERVER + 'cap: stat 7 has min_total 0.2 above max_total 0.1']),
    ('cap min above max (6 significant digits)', replace('caps.csv', '7|50|', '7|1.00001|1.00002'), False, 1,
     [SERVER + 'cap: stat 7 has min_total 1.00002 above max_total 1.00001']),
    ('group id 0', append('groups.csv', '0|1|zero'), False, 1,
     [SERVER + 'group 0: id 0 means no group']),
    ('group max_held 0', replace('groups.csv', '5|1|', '5|0|'), False, 1,
     [SERVER + 'group 5: max_held 0 (at least 1)']),
    # --- schema (the table shapes; the INSERT would fail or truncate)
    ('unknown column', lambda d: write(d, 'nodes.csv', NL.join((l + ('|colour' if k == 0 else '|red')) if l else l
                                                              for k, l in enumerate(read(d, 'nodes.csv').split(NL)))), False, 1,
     [TOOLE + "nodes.csv: column 'colour' is not a column of mw_meta_node (columns: id, kind, x, y, start_role, world_tag, "
      "exclusive_group, cost, role_mask, band, icon, name, flavor)"]),
    ('overlong name (49 characters)', replace('nodes.csv', '||Haste|', '||' + 'H' * 49 + '|'), False, 1,
     [TOOLE + "nodes.csv:7: name is 49 characters, the column holds at most 48: '" + 'H' * 49 + "'"]),
    ('overlong node text (1025 characters)', append('node_text.csv', '103|2|0|' + 'x' * 1025), False, 1,
     [TOOLE + "node_text.csv:4: text is 1025 characters, the column holds at most 1024: '" + 'x' * 60 + "...'"]),
    ('x outside SMALLINT', replace('nodes.csv', '104|2|50|0|', '104|2|40000|0|'), False, 1,
     [TOOLE + 'nodes.csv:9: x 40000 is outside the column range -32768-32767']),
    ('negative in an unsigned column', replace('nodes.csv', '104|2|50|0|0|255|5|', '104|2|50|0|0|255|-5|'), False, 1,
     [TOOLE + 'nodes.csv:9: exclusive_group -5 is outside the column range 0-65535']),
    ('not an integer', replace('edges.csv', '1|101|0|0|0', '1|101|0|1.5|0'), False, 1,
     [TOOLE + "edges.csv:2: cx '1.5' is not an integer"]),
    ('value nan', replace('effects.csv', '101|0|1|2|0', '101|0|1|nan|0'), False, 1,
     [TOOLE + "effects.csv:2: value 'nan' is not a decimal number"]),
    ('NULL in a NOT NULL float', replace('effects.csv', '101|0|1|2|0', '101|0|1|NULL|0'), False, 1,
     [TOOLE + "effects.csv:2: value 'NULL' is not a decimal number"]),
    ('duplicate primary key', append('effects.csv', '101|0|3|1|0'), False, 1,
     [TOOLE + 'effects.csv:7: duplicate primary key (node, idx) = (101, 0) of mw_meta_node_effect, first at line 2']),
    ('duplicate stat text key', append('stat_text.csv', '1|33|0|1|Max HP|{v}% Max HP again'), False, 1,
     [TOOLE + 'stat_text.csv:7: duplicate primary key (stat, worlds) = (1, 33) of mw_meta_stat_text, first at line 2']),
    ('required column missing', put('effects.csv', 'node|stat|value|flags\n101|1|2|0\n'), False, 1,
     [TOOLE + "effects.csv: required column 'idx' of mw_meta_node_effect is missing (NOT NULL without a default)"]),
    ('table file missing', remove_file('caps.csv'), False, 1,
     [TOOLE + 'caps.csv: missing (every grid table file is required; a table with no rows is a header-only file)']),
    ('field count', append('edges.csv', '1|102|0|0'), False, 1,
     [TOOLE + 'edges.csv:9: 4 fields, the header has 5']),
    ('field count on a nodes.csv row (no node_ids cascade)',
     replace('nodes.csv', '104|2|50|0|0|255|5|1|6|1||Precision|', '104|2|50|0|0|255|5|1|6|1||Precision'), False, 1,
     [TOOLE + 'nodes.csv:9: 12 fields, the header has 13']),
    ('worlds outside SMALLINT UNSIGNED', replace('node_text.csv', '103|1|33|', '103|1|65536|'), False, 1,
     [TOOLE + 'node_text.csv:3: worlds 65536 is outside the column range 0-65535']),
    # --- FLOAT: range (a tool/schema rule: MySQL refuses or clamps, the server never reads it) and the 6-significant-digit rule
    ('value overflows float32', replace('effects.csv', '101|0|1|2|0', '101|0|1|1e39|0'), False, 1,
     [TOOLE + "effects.csv:2: value '1e39' is outside the FLOAT range (at most 3.40282e+38 either way): MySQL refuses or clamps it"]),
    ('value overflows float64 (inf)', replace('effects.csv', '101|0|1|2|0', '101|0|1|-1e400|0'), False, 1,
     [TOOLE + "effects.csv:2: value '-1e400' is outside the FLOAT range (at most 3.40282e+38 either way): MySQL refuses or clamps it"]),
    ('cap bound overflows float32', replace('caps.csv', '7|50|', '7|1e39|'), False, 1,
     [TOOLE + "caps.csv:2: max_total '1e39' is outside the FLOAT range (at most 3.40282e+38 either way): MySQL refuses or clamps it"]),
    ('value with 7 significant digits (integer)', replace('effects.csv', '101|0|1|2|0', '101|0|1|1234567|0'), False, 1,
     [TOOLE + "effects.csv:2: value '1234567' needs 7 significant digits, more than the 6 MySQL sends for a FLOAT column "
      "(the server would read 1.23457e+06); write at most 6"]),
    ('value with 7 significant digits (fraction)', replace('effects.csv', '101|1|7|0.5|0', '101|1|7|0.1234567|0'), False, 1,
     [TOOLE + "effects.csv:3: value '0.1234567' needs 7 significant digits, more than the 6 MySQL sends for a FLOAT column "
      "(the server would read 0.123457); write at most 6"]),
    # The review's S1 case: the server reads 1 and 1 and accepts it, so the cap rule must not fire; the precision rule refuses it
    ('cap 1|1.0000001 (precision rule, not the cap rule)', replace('caps.csv', '7|50|', '7|1|1.0000001'), False, 1,
     [TOOLE + "caps.csv:2: min_total '1.0000001' needs 8 significant digits, more than the 6 MySQL sends for a FLOAT column "
      "(the server would read 1); write at most 6"]),
    # --- reading (encoding, lines, header)
    ('byte order mark', lambda d: write(d, 'edges.csv', chr(0xFEFF) + read(d, 'edges.csv')), False, 1,
     [TOOLE + 'edges.csv: starts with a byte order mark (UTF-8 without BOM expected)']),
    ('not UTF-8', put_bytes('nodes.csv', ok_bytes('nodes.csv').replace(b'||Haste|', b'||Hast\xe9|')), False, 1,
     [TOOLE + 'nodes.csv: not UTF-8 (byte 0xE9 at offset %d)' % (ok_bytes('nodes.csv').index(b'||Haste|') + 6)]),
    ('empty line in the middle', replace('edges.csv', '3|104|0|0|0\n', '3|104|0|0|0\n\n'), False, 1,
     [TOOLE + 'edges.csv:6: empty line']),
    ('duplicate header column', put('groups.csv', 'id|max_held|note|note\n5|1|a|b\n'), False, 1,
     [TOOLE + "groups.csv: column 'note' appears twice in the header"]),
    # --- the tool's rules (registry copy, node_ids.csv)
    ('unit not the registry', replace('stat_text.csv', '7|37|1|1|', '7|37|0|1|'), False, 1,
     [TOOLE + 'stat_text.csv:3: stat 7 unit 0 does not match the registry (registry CritChancePts: unit 1, what the wire sends)']),
    ('good not the registry', replace('stat_text.csv', '9|0|0|-1|', '9|0|0|1|'), False, 1,
     [TOOLE + 'stat_text.csv:4: stat 9 good 1 does not match the registry (registry CastTimePct: good -1, what the wire sends)']),
    ('unit of an unregistered stat', append('stat_text.csv', '99|0|0|1|Future|{v} future'), False, 1,
     [TOOLE + 'stat_text.csv:7: stat 99 unit 0 does not match the registry (not a registered stat: unit 255, what the wire sends)',
      TOOLE + 'stat_text.csv:7: stat 99 good 1 does not match the registry (not a registered stat: good 0, what the wire sends)',
      NOTE + 'stat texts for stats the registry does not know (sent, never used until registered): 99']),
    ('node not in node_ids', seq(append('nodes.csv', '107|1|-50|-50|0|255|0|1|0|1||New|'), append('edges.csv', '1|107|0|0|0')), False, 1,
     [TOOLE + 'nodes.csv: node 107 is not in node_ids.csv']),
    ('retired id reused', seq(append('nodes.csv', '105|1|-50|-50|0|255|0|1|0|1||Old|'), append('edges.csv', '1|105|0|0|0')), False, 1,
     [TOOLE + 'nodes.csv: node 105 is retired in node_ids.csv (line 10): a retired id is never reused']),
    ('active id not in nodes', replace('node_ids.csv', 'old-slot|Minor|105|1|3', 'old-slot|Minor|105|1|'), False, 1,
     [TOOLE + 'node_ids.csv: id 105 is active (no retired_version, line 10) but not in nodes.csv']),
    ('duplicate id in node_ids', append('node_ids.csv', 'grit-again|Minor|101|1|'), False, 1,
     [TOOLE + 'node_ids.csv:11: id 101 appears twice (ids are never reused)']),
    ('bad node_ids header', replace('node_ids.csv', 'gen_id|type|id|first_version|retired_version', 'gen_id|type|id|first_version|retired'),
     False, 1,
     [TOOLE + 'node_ids.csv: needs the columns id and retired_version']),
]

# The server's notes: logged by the server, the grid stays valid.  Default: written (exit 0) with the note; --strict: refused
NOTES = [
    ('used stat with no stat text', put('stat_text.csv', read(OK, 'stat_text.csv').replace('9|0|0|-1|Cast Time|{v}% Cast Time\n', '')),
     NOTE + 'stats used by effects with no mw_meta_stat_text row (the client shows "Meta stat <id> <value>"): 9'),
    ('stat text for an unregistered stat', append('stat_text.csv', '99|0|255|0|Future|{v} future'),
     NOTE + 'stat texts for stats the registry does not know (sent, never used until registered): 99'),
    ('stat text outside the world set', append('stat_text.csv', '33|1|0|1|Max HP|{v}% Max HP'),
     NOTE + "stat texts naming a world outside the stat's world set (the stat does nothing there): 33"),
    ('effect on a stat no world reads', seq(append('effects.csv', '102|1|13|5|0'), append('stat_text.csv', '13|0|0|0|Threat|{v}% Threat')),
     NOTE + 'effects on stats no world reads yet (registered, no read site): 13'),
    ('start node with effects', append('effects.csv', '1|0|1|1|0'),
     NOTE + 'start nodes with effect rows (start nodes carry no stats in the design): 1'),
    ("name with '|'", replace('nodes.csv', '||Haste|', '||"Ha|ste"|'),
     NOTE + "node names with '|' (their chat link can never validate): 102"),
    ('group named by a node, no row', put('groups.csv', 'id|max_held|note\n'),
     NOTE + 'exclusive groups with no mw_meta_group row hold at most 1 node: 5'),
    ('role with no start', seq(replace('nodes.csv', '4|0|-100|100|4|', '4|1|-100|100|0|')),
     NOTE + 'no start node for role 4: a character of that role has no entry point'),
]


def materialize(mutation, root, name):
    d = os.path.join(root, re.sub(r'[^A-Za-z0-9]+', '_', name))
    shutil.copytree(OK, d)
    mutation(d)
    return d


def reported(text):
    """The multiset of error and note lines the tool printed (its own errors, the server's errors and notes)."""
    return collections.Counter(l for l in text.splitlines() if l.startswith((SERVER, NOTE, TOOLE)))


def test_broken(root):
    for name, mutation, strict, want_rc, want_lines in BROKEN:
        d = materialize(mutation, root, name)
        out = os.path.join(root, 'out_' + os.path.basename(d) + '.sql')
        rc, text = run(d, out, strict)
        got = reported(text)
        want = collections.Counter(want_lines)
        written = os.path.exists(out)
        ok = rc == want_rc and got == want and not written and 'nothing written' in text
        record('broken: ' + name, ok, '' if ok else 'rc=%d written=%s missing=%r extra=%r\n%s' %
               (rc, written, list((want - got).elements()), list((got - want).elements()), text))


def test_notes(root):
    for name, mutation, note in NOTES:
        d = materialize(mutation, root, 'note ' + name)
        out = os.path.join(root, 'out_note_' + os.path.basename(d) + '.sql')
        rc, text = run(d, out)
        want = collections.Counter([note])
        ok1 = rc == 0 and reported(text) == want and os.path.exists(out)
        out2 = out + '.strict.sql'
        rc2, text2 = run(d, out2, strict=True)
        ok2 = rc2 == 1 and reported(text2) == want and not os.path.exists(out2) and '--strict: notes refuse' in text2
        record('note: ' + name + ' (written by default, refused with --strict)', ok1 and ok2,
               '' if ok1 and ok2 else 'default rc=%d strict rc=%d\n%s\n%s' % (rc, rc2, text, text2))


def test_real(root):
    a = os.path.join(root, 'real_1.sql')
    b = os.path.join(root, 'real_2.sql')
    rc1, t1 = run(REAL, a)
    rc2, t2 = run(REAL, b)
    ok = rc1 == 0 and rc2 == 0 and os.path.exists(a) and os.path.exists(b) and md5(a) == md5(b)
    want = ("Meta Progression: grid v2 'r2 69561d8bfede': 441 nodes, 4 start nodes (roles 1 2 3 4), 478 edges, 1057 effects, 21 caps, "
            "0 groups, 29 node texts, 61 stat texts: valid")
    ok = ok and want in t1.splitlines() and 'grid error' not in t1 and 'Meta Progression grid:' not in t1
    record('real r2 grid: accepted, two runs byte-identical', ok, ('md5 %s' % md5(a)) if ok else t1)
    if ok:
        rows = sql_rows(a)
        counts = {k: len(v) for k, v in rows.items()}
        want_counts = {'mw_meta_grid': 1, 'mw_meta_node': 441, 'mw_meta_edge': 478, 'mw_meta_node_effect': 1057, 'mw_meta_node_text': 29,
                       'mw_meta_stat_text': 61, 'mw_meta_cap': 21}
        record('real r2 grid: row counts in the SQL', counts == want_counts, repr(counts))
        rc3, t3 = run(REAL, os.path.join(root, 'real_strict.sql'), strict=True)
        record('real r2 grid: valid with --strict too (no server notes)', rc3 == 0, '' if rc3 == 0 else t3)
        record('real r2 grid: SQL values equal the CSV fields', roundtrip(REAL, rows), '')


def test_fixture(root):
    a = os.path.join(root, 'ok_1.sql')
    b = os.path.join(root, 'ok_2.sql')
    rc1, t1 = run(OK, a)
    rc2, _ = run(OK, b)
    ok = rc1 == 0 and rc2 == 0 and md5(a) == md5(b) and 'grid error' not in t1 and 'Meta Progression grid:' not in t1
    record('fixture: valid, two runs byte-identical', ok, ('md5 %s' % md5(a)) if ok else t1)
    # Row order in the CSVs does not change the file (rows are written in primary key order)
    d = os.path.join(root, 'ok_shuffled')
    shutil.copytree(OK, d)
    for f in ('nodes.csv', 'edges.csv', 'effects.csv', 'stat_text.csv'):
        lines = read(d, f).rstrip('\n').split('\n')
        write(d, f, '\n'.join([lines[0]] + lines[1:][::-1]) + '\n')
    c = os.path.join(root, 'ok_shuffled.sql')
    rc3, t3 = run(d, c)
    record('fixture: reversed CSV rows give the same SQL (all but the header comment, which digests the source bytes)',
           rc3 == 0 and sql_body(c) == sql_body(a), '' if rc3 == 0 else t3)
    # The SQL parsed back: every value (quotes, backslashes, non-ASCII, NULL) equals the CSV field
    rows = sql_rows(a)
    record('fixture: SQL values equal the CSV fields (escaping round trip)', roundtrip(OK, rows), '')
    with open(a, 'rb') as f:
        data = f.read()
    checks = [b"'Kai\xcc\x88" not in data, "'Kaï''s \"Grit\", 5%'".encode('utf-8') in data, b"'back\\\\slash; semi; comma" in data,
              b'(101, 103, 2, -10, 20)' in data, b'(1, 0, -100, -100, 1, 255' in data, b'(28, 1, NULL)' in data, b'(9, NULL, -50)' in data,
              b'\r' not in data, data.count(b'START TRANSACTION;') == 1 and data.rstrip().endswith(b'COMMIT;'),
              b'DELETE FROM `mw_meta_grid`;' in data and b'INSERT INTO `mw_meta_grid` (`id`, `version`, `name`) VALUES\n(1, 7, ' in data,
              b'`unit`' not in data and b'`good`' not in data]
    record('fixture: SQL text (escapes, negative coordinates, orbit edge, NULL caps, LF, one transaction, grid row, no unit/good)',
           all(checks), repr(checks))
    # An empty table writes its DELETE and no INSERT
    d2 = os.path.join(root, 'ok_nogroups')
    shutil.copytree(OK, d2)
    write(d2, 'groups.csv', 'id|max_held|note\n')
    e = os.path.join(root, 'ok_nogroups.sql')
    run(d2, e)
    with open(e, 'rb') as f:
        data2 = f.read()
    record('fixture: an empty table gets its DELETE and no INSERT',
           b'DELETE FROM `mw_meta_group`;' in data2 and b'INSERT INTO `mw_meta_group`' not in data2, '')


def test_accepted(root):
    """Inputs that must be accepted: 6-significant-digit FLOATs, an empty nullable FLOAT, blank lines at the end of a file."""
    base = os.path.join(root, 'acc_base.sql')
    run(OK, base)
    # FLOAT values with at most 6 significant digits pass and are written as written (leading and trailing zeros are not significant)
    d = materialize(seq(replace('effects.csv', '101|0|1|2|0', '101|0|1|123456|0'), replace('effects.csv', '101|1|7|0.5|0', '101|1|7|-12.3456|0'),
                        replace('effects.csv', '102|0|9|-1|0', '102|0|9|-0.000123456|0'), replace('effects.csv', '104|0|32|10|1', '104|0|32|1200000|1'),
                        replace('caps.csv', '7|50|', '7|999999|1.00001')), root, 'acc six digits')
    out = os.path.join(root, 'acc_six.sql')
    rc, text = run(d, out, strict=True)
    data = open(out, 'rb').read() if os.path.exists(out) else b''
    checks = [rc == 0, not reported(text), b'(101, 0, 1, 123456, 0)' in data, b'(101, 1, 7, -12.3456, 0)' in data,
              b'(102, 0, 9, -0.000123456, 0)' in data, b'(104, 0, 32, 1200000, 1)' in data, b'(7, 999999, 1.00001)' in data]
    record('accepted: FLOAT values with 6 significant digits (123456, -12.3456, -0.000123456, 1200000, caps 999999 / 1.00001), written as is',
           all(checks), '' if all(checks) else '%r\n%s' % (checks, text))
    # An empty nullable FLOAT (a cap bound) is NULL, the same as the text NULL
    d = materialize(replace('caps.csv', '28|1|NULL', '28|1|'), root, 'acc empty cap')
    out = os.path.join(root, 'acc_empty_cap.sql')
    rc, text = run(d, out, strict=True)
    data = open(out, 'rb').read() if os.path.exists(out) else b''
    ok = rc == 0 and b'(7, 50, NULL)' in data and b'(28, 1, NULL)' in data and b'(9, NULL, -50)' in data and sql_body(out) == sql_body(base)
    record("accepted: an empty nullable FLOAT field is written as NULL (caps '7|50|', '28|1|')", ok, '' if ok else text)
    # Blank lines at the end of a file are ignored (an editor's final newline); the SQL body is unchanged
    d = materialize(seq(append('groups.csv', ''), append('edges.csv', '\n'), append('node_ids.csv', '')), root, 'acc trailing blank')
    out = os.path.join(root, 'acc_trailing.sql')
    rc, text = run(d, out, strict=True)
    ok = rc == 0 and not reported(text) and os.path.exists(out) and sql_body(out) == sql_body(base)
    record('accepted: blank lines at the end of a file are ignored (same SQL body)', ok, '' if ok else text)


def test_header_safety(root):
    # A grid name with a newline (a quoted CSV field) must not end the header comment and put live SQL in the file
    d = materialize(put('grid.csv', 'id|version|name\n1|7|"x\nDELETE FROM y;"\n'), root, 'newline name')
    out = os.path.join(root, 'newline_name.sql')
    rc, text = run(d, out)
    with open(out, 'rb') as f:
        lines = f.read().split(b'\n')
    live = [l for l in lines if l.startswith(b'DELETE FROM y')]
    ok = rc == 0 and not live and b"(1, 7, 'x\\nDELETE FROM y;');" in lines
    record('a newline in the grid name stays inside the header comment and is escaped in the INSERT', ok, '' if ok else text)
    # Non-cp1252 text in the printed summary (fixture_ok's grid name) runs through a pipe without an encoding error
    rc2, text2 = run(OK)
    record('a non-cp1252 grid name prints through a pipe (UTF-8 output)', rc2 == 0 and "grid v7 'fixture small → 测'" in text2,
           '' if rc2 == 0 else text2)


def test_untouched(root):
    d = materialize(replace('edges.csv', '1|101|0|0|0', '1|101|3|0|0'), root, 'untouched')
    out = os.path.join(root, 'existing.sql')
    with open(out, 'wb') as f:
        f.write(b'SENTINEL\n')
    rc, _ = run(d, out)
    with open(out, 'rb') as f:
        same = f.read() == b'SENTINEL\n'
    record('refusal leaves an existing --out file untouched (and no .tmp)', rc == 1 and same and not os.path.exists(out + '.tmp'), '')
    rc2, t2 = run(OK)
    record('validate only (no --out) writes nothing', rc2 == 0 and 'nothing written' in t2, '')


# ------------------------------------------------------------------------------------------------ SQL parsed back
TOKEN = re.compile(r"\s*(?:(NULL)|('(?:[^'\\]|''|\\.)*')|(-?[0-9][0-9.eE+-]*))\s*(,|\))")


def unescape(s):
    body = s[1:-1]
    out = []
    i = 0
    while i < len(body):
        ch = body[i]
        if ch == '\\':
            nx = body[i + 1]
            out.append({'n': '\n', 'r': '\r', '0': '\0', 'Z': '\x1a'}.get(nx, nx))
            i += 2
        elif ch == "'":
            out.append("'")
            i += 2
        else:
            out.append(ch)
            i += 1
    return ''.join(out)


def sql_rows(path):
    """{table: [[value text, ...]]} from the INSERT statements (strings unescaped, NULL as None)."""
    with open(path, encoding='utf-8') as f:
        text = f.read()
    tables = {}
    for m in re.finditer(r'INSERT INTO `(\w+)` \(([^)]*)\) VALUES\n(.*?);\n', text, re.S):
        rows = tables.setdefault(m.group(1), [])
        for line in m.group(3).split('\n'):
            assert line.startswith('(')
            pos = 1
            vals = []
            while True:
                t = TOKEN.match(line, pos)
                assert t, (line, pos)
                vals.append(None if t.group(1) else unescape(t.group(2)) if t.group(2) else t.group(3))
                pos = t.end()
                if t.group(4) == ')':
                    break
            rows.append(vals)
    return tables


def roundtrip(csv_dir, rows):
    import csv
    files = {'mw_meta_grid': 'grid.csv', 'mw_meta_node': 'nodes.csv', 'mw_meta_edge': 'edges.csv', 'mw_meta_node_effect': 'effects.csv',
             'mw_meta_node_text': 'node_text.csv', 'mw_meta_stat_text': 'stat_text.csv', 'mw_meta_cap': 'caps.csv', 'mw_meta_group': 'groups.csv'}
    order = {'mw_meta_node': ['id', 'kind', 'x', 'y', 'start_role', 'world_tag', 'exclusive_group', 'cost', 'role_mask', 'band', 'icon', 'name', 'flavor'],
             'mw_meta_stat_text': ['stat', 'worlds', 'name', 'format']}
    for table, fname in files.items():
        with open(os.path.join(csv_dir, fname), encoding='utf-8', newline='') as f:
            recs = list(csv.reader(f, delimiter='|'))
        header, body = recs[0], recs[1:]
        cols = order.get(table, header)
        want = sorted(([None if (table == 'mw_meta_cap' and r[header.index(c)] in ('', 'NULL')) else r[header.index(c)] for c in cols]
                       for r in body), key=lambda v: str(v))
        got = sorted(rows.get(table, []), key=lambda v: str(v))
        if want != got:
            print('    roundtrip mismatch in %s' % table)
            return False
    return True


# ------------------------------------------------------------------------------------------------ drift against the C++ source
def test_drift():
    cpp = os.path.join(SRC, 'MWMetaMgr.cpp')
    hdr = os.path.join(SRC, 'MWMeta.h')
    if not (os.path.isfile(cpp) and os.path.isfile(hdr)):
        record('drift: registry and messages vs the C++ source', False, 'source not found at ' + SRC)
        return
    sys.dont_write_bytecode = True     # no __pycache__ beside the tool
    sys.path.insert(0, os.path.dirname(TOOL))
    import gen_meta_sql as g
    with open(hdr, encoding='utf-8') as f:
        h = f.read()
    with open(cpp, encoding='utf-8') as f:
        c = f.read()
    enum = {m.group(1): int(m.group(2)) for m in re.finditer(r'\b(MW_META_STAT_[A-Z0-9_]+)\s*=\s*(\d+)', h)}
    units = {'U_PCT': 0, 'U_PTS': 1, 'U_FLAT': 2, 'U_SEC': 3, 'U_MECH': 4}
    worlds = {'W_CORE': g.W_CORE, 'W_CORE_COH': g.W_CORE_COH, 'W_CORE_RO': g.W_CORE_RO, 'W_ALL': g.W_ALL, 'W_NONE': 0,
              'MW_META_WORLD_COH': g.W_COH, 'MW_META_WORLD_RO': g.W_RO, 'MW_META_WORLD_WOW': g.W_WOW, 'MW_META_WORLD_EQ': g.W_EQ}
    body = c[c.index('MWMetaStatRow constexpr STAT_ROWS[]'):]
    body = body[:body.index('};')]
    reg = {}
    for m in re.finditer(r'\{\s*(MW_META_STAT_\w+),\s*\{\s*"(\w+)",\s*(-?\d+),\s*(\w+),\s*(\w+)\s*\}\s*\}', body):
        reg[enum[m.group(1)]] = (m.group(2), int(m.group(3)), units[m.group(4)], worlds[m.group(5)])
    ok_reg = reg == g.STAT_REGISTRY and len(reg) == 64
    consts = [('MAX_MW_ROLES', r'MAX_MW_ROLES\s*=\s*(\d+)', os.path.join(SRC, 'MWClasses.h'), g.MAX_MW_ROLES),
              ('MAX_MW_WORLDS', r'MAX_MW_WORLDS\s*=\s*(\d+)', os.path.join(SRC, '..', '..', 'Globals', 'MWWorlds.h'), g.MAX_MW_WORLDS),
              ('MW_META_EFFECT_KNOWN_FLAGS', r'MW_META_EFFECT_KNOWN_FLAGS\s*=\s*(0x[0-9A-Fa-f]+|\d+)', hdr, g.MW_META_EFFECT_KNOWN_FLAGS),
              ('MW_META_EDGE_SHAPE_MAX', r'MW_META_EDGE_SHAPE_MAX\s*=\s*(\d+)', hdr, g.MW_META_EDGE_SHAPE_MAX),
              ('MW_META_STAT_COUNT', r'MW_META_STAT_COUNT\s*=\s*(\d+)', hdr, g.MW_META_STAT_COUNT),
              ('MW_META_GROUP_DEFAULT_MAX_HELD', r'MW_META_GROUP_DEFAULT_MAX_HELD\s*=\s*(\d+)', hdr, g.MW_META_GROUP_DEFAULT_MAX_HELD),
              ('MW_META_EDGE_SHAPE_ARC_CENTER', r'MW_META_EDGE_SHAPE_ARC_CENTER\s*=\s*(\d+)', hdr, g.MW_META_EDGE_SHAPE_ARC_CENTER),
              ('MW_META_NODE_KIND_START', r'MW_META_NODE_KIND_START\s*=\s*(\d+)', hdr, g.MW_META_NODE_KIND_START)]
    bad = []
    for name, rx, path, want in consts:
        with open(os.path.normpath(path), encoding='utf-8') as f:
            m = re.search(rx, f.read())
        if not m or int(m.group(1), 0) != want:
            bad.append(name)
    record('drift: the tool\'s registry equals STAT_ROWS (64 rows) and its constants equal the headers', ok_reg and not bad,
           '' if ok_reg and not bad else 'registry %s, constants %r' % ('ok' if ok_reg else 'DIFFERS', bad))
    # Messages, both ways: every server error/note format and log line of the grid load has its counterpart in the tool (or is on
    # SERVER_ONLY with a reason), and every message format the tool prints as the server's is one of them
    cpp_fmts = server_formats(c)
    tool_fmts = tool_formats(g.__file__)
    stale = sorted(k for k in SERVER_ONLY if k not in cpp_fmts)
    not_in_tool = sorted(f for f in cpp_fmts if f not in tool_fmts and f not in SERVER_ONLY)
    not_in_server = sorted(f for f in tool_fmts if f not in cpp_fmts)
    on_list_but_in_tool = sorted(k for k in SERVER_ONLY if k in tool_fmts)
    ok = cpp_fmts and tool_fmts and not (stale or not_in_tool or not_in_server or on_list_but_in_tool)
    record('drift: server message formats <-> tool, both ways (%d server formats, %d server-only on the allow-list, %d tool formats)' %
           (len(cpp_fmts), len(SERVER_ONLY), len(tool_fmts)), bool(ok),
           '' if ok else ('no server formats read: a push or LOG call has a format that is not a plain literal; ' if not cpp_fmts else '') +
                         'server formats with no tool counterpart %r; tool formats not in the server %r; allow-list entries no longer in '
                         'the server %r; allow-list entries the tool does print %r' % (not_in_tool, not_in_server, stale, on_list_but_in_tool))


# Server log formats the tool deliberately does not print, each with its reason
SERVER_ONLY = {
    'Meta Progression: {}: it stays off':
        'no grid (no grid row, no nodes): the tool always needs the grid row (tool rule), so it never writes an empty grid',
    'Meta Progression: {}: Meta Progression is off until the grid is fixed and the server restarted':
        'on errors the tool prints the summary without this suffix, then its own REFUSED line (review N7, cosmetic)',
    'Meta Progression top levels: {}': 'runtime state (DescribeTopLevels), not a grid rule',
    'Meta Progression grid v{}: {} SMSG_MW_META_GRID pages built, {} bytes': 'runtime page building, not a grid rule',
    '>> Loaded the Meta Progression grid in {} ms': 'load timing, not a grid rule',
}


def function_body(src, signature):
    """The text of a C++ function from its signature line to the next closing brace in column 0."""
    i = src.index(signature)
    j = src.index('\n}', i)
    return src[i:j]


C_STRING = r'"((?:[^"\\\n]|\\.)*)"'


def c_unescape(text):
    return re.sub(r'\\(.)', lambda m: {'n': '\n', 't': '\t'}.get(m.group(1), m.group(1)), text)


def server_formats(c):
    """{format}: the errors/notes pushes of CheckMetaWorldsMask, MWMetaGrid::LoadFromDB and MWMetaGrid::Validate, and the log lines of
    MWMetaMgr::LoadFromDB (the prefixes the server prints them with, and its other lines)."""
    out = set()
    calls = found = 0
    for sig in ('void CheckMetaWorldsMask(', 'void MWMetaGrid::LoadFromDB()', 'void MWMetaGrid::Validate()'):
        body = function_body(c, sig)
        calls += len(re.findall(r'\b(?:errors|notes)\s*\.\s*(?:push_back|emplace_back|insert|emplace)\s*\(', body))
        for m in re.finditer(r'\b(?:errors|notes)\.push_back\(\s*(?:Acore::StringFormat\(\s*)?' + C_STRING, body):
            out.add(c_unescape(m.group(1)))
            found += 1
    body = function_body(c, 'void MWMetaMgr::LoadFromDB()')
    calls += len(re.findall(r'\bLOG_[A-Z]+\s*\(', body))
    for m in re.finditer(r'\bLOG_[A-Z]+\(\s*[A-Za-z_."]+\s*,\s*' + C_STRING, body):
        out.add(c_unescape(m.group(1)))
        found += 1
    # A push or log call whose format is not a literal this parser reads would be invisible to the comparison: fail instead
    return out if calls == found else set()


def tool_formats(path):
    """{format in fmt's form}: the first argument of every E.append / N.append in the tool (the server's errors and notes) and of every
    print of a 'Meta Progression' line (the server's log prefixes), %d/%s -> {}, %02X -> {:02X}, %04X -> {:04X}."""
    with open(path, encoding='utf-8') as f:
        tree = ast.parse(f.read())
    out = set()
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call) and node.args):
            continue
        f = node.func
        is_append = isinstance(f, ast.Attribute) and f.attr == 'append' and isinstance(f.value, ast.Name) and f.value.id in ('E', 'N')
        is_print = isinstance(f, ast.Name) and f.id == 'print'
        if not (is_append or is_print):
            continue
        a = node.args[0]
        if isinstance(a, ast.BinOp) and isinstance(a.op, ast.Mod):
            a = a.left
        if not (isinstance(a, ast.Constant) and isinstance(a.value, str)):
            continue
        if is_print and not a.value.startswith('Meta Progression'):
            continue
        out.add(a.value.replace('%02X', '{:02X}').replace('%04X', '{:04X}').replace('%d', '{}').replace('%s', '{}').replace('%%', '%'))
    return out


def main():
    try:
        sys.stdout.reconfigure(encoding='utf-8', errors='backslashreplace')     # failure details carry the fixture's non-cp1252 name
    except (AttributeError, ValueError):
        pass
    root = tempfile.mkdtemp(prefix='gen_meta_sql_test_')
    try:
        test_drift()
        test_real(root)
        test_fixture(root)
        test_accepted(root)
        test_header_safety(root)
        test_untouched(root)
        test_broken(root)
        test_notes(root)
    finally:
        shutil.rmtree(root, ignore_errors=True)
    passed = sum(1 for _, ok in RESULTS if ok)
    print('\n%d cases: %d PASS, %d FAIL' % (len(RESULTS), passed, len(RESULTS) - passed))
    return 0 if passed == len(RESULTS) else 1


if __name__ == '__main__':
    sys.exit(main())
