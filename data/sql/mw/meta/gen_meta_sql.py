#!/usr/bin/env python3
"""MergedWorlds Meta grid: CSV -> one whole-replace world SQL file (MW-DEV metagrid plan chunk 4, M12-writer).

    python -I gen_meta_sql.py <csv dir> --out <file.sql> [--strict]
    python -I gen_meta_sql.py <csv dir>                     (validate only, nothing written)

Reads the grid CSVs that the generator's --emit writes (UTF-8, '|'-delimited, Python csv dialect, header row = table column
names) and writes ONE world SQL file that replaces the whole grid: DELETE every row of every grid table, INSERT every row, and
the mw_meta_grid row (id 1, version, name), in one transaction.  Applying the file twice leaves the same table contents; the same
input gives a byte-identical file.

Before anything is written, the rows are checked:
  * schema: the file -> table map below (an unknown column is refused), every value against its column type (integer ranges,
    FLOAT, VARCHAR length in characters), duplicate primary keys and the UNIQUE(x, y) cell; a FLOAT value with more than 6
    significant digits is refused (the server reads MySQL's 6-digit text of the column, so tool and server would see different numbers);
  * server: the same rules as the server's loader and validator (MWMetaGrid::LoadFromDB and MWMetaGrid::Validate in
    src/server/game/Entities/Player/MWMetaMgr.cpp), printed with the server's exact text ("Meta Progression grid error: ...");
    the server's notes are printed the same way ("Meta Progression grid: ...") and refuse only with --strict;
  * stat_text.csv's unit and good columns (not table columns) against the stat registry below (what the server sends on the
    wire in part 5), and node_ids.csv (not a table) against nodes.csv.
Any error: every error is listed, nothing is written (an existing --out file is left as it was), exit status 1.

The stat registry is a copy of STAT_ROWS in MWMetaMgr.cpp (30-M3b-core); test/run_tests.py compares it with the source.
"""

import argparse
import csv
import decimal
import hashlib
import io
import math
import os
import re
import struct
import sys

TOOL = 'gen_meta_sql.py'

# ---------------------------------------------------------------------------------------------------------------- the registry
# Copy of STAT_ROWS (MWMetaMgr.cpp, 30-M3b-core): id -> (name, good, unit, worlds).  Units: 0 pct, 1 pts, 2 flat, 3 sec, 4 mech.
# Worlds: bit 1 << MW_WORLD_*: WoW 0x01, RO 0x02, CoH 0x04, EQ 0x20.  Any id not here is not a stat (unit 255 and good 0 on the wire).
W_WOW, W_RO, W_COH, W_EQ = 0x01, 0x02, 0x04, 0x20
W_CORE = W_WOW | W_EQ
W_CORE_COH = W_CORE | W_COH
W_CORE_RO = W_CORE | W_RO
W_ALL = W_CORE | W_RO | W_COH
U_PCT, U_PTS, U_FLAT, U_SEC, U_MECH, U_UNKNOWN = 0, 1, 2, 3, 4, 255

STAT_REGISTRY = {
    1: ('MaxHealthPct', 1, U_PCT, W_CORE),
    2: ('MaxManaPct', 1, U_PCT, W_CORE),
    3: ('PhysicalDamagePct', 1, U_PCT, W_CORE_COH),
    4: ('MagicDamagePct', 1, U_PCT, W_CORE_COH),
    5: ('HealingDonePct', 1, U_PCT, W_ALL),
    6: ('DamageTakenPct', -1, U_PCT, W_CORE_COH),
    7: ('CritChancePts', 1, U_PTS, W_CORE_COH),
    8: ('AttackSpeedPct', 1, U_PCT, W_CORE_RO),
    9: ('CastTimePct', -1, U_PCT, W_ALL),
    10: ('MoveSpeedPct', 1, U_PCT, W_ALL),
    11: ('HealthRegenPct', 1, U_PCT, W_ALL),
    12: ('PowerRegenPct', 1, U_PCT, W_ALL),
    13: ('ThreatPct', 0, U_PCT, 0),
    14: ('AvoidancePts', 1, U_PTS, 0),
    15: ('ControlDurationPct', -1, U_PCT, 0),
    17: ('PetDamagePct', 1, U_PCT, W_ALL),
    18: ('ClassSwitchCastPct', -1, U_PCT, 0),
    19: ('MinorScalePct', 1, U_PCT, 0),
    20: ('ElementalBalance', 1, U_MECH, W_ALL),
    22: ('UnstableCompanion', 1, U_MECH, W_ALL),
    25: ('RetributiveBlock', 1, U_MECH, W_ALL),
    26: ('LuckyStrike', 1, U_MECH, W_ALL),
    28: ('CloseQuartersCasting', 1, U_MECH, W_ALL),
    29: ('LingeringWounds', 1, U_MECH, W_ALL),
    31: ('DesperateCasting', 1, U_MECH, W_ALL),
    32: ('MaxHealthFlat', 1, U_FLAT, W_CORE),
    33: ('MaxHealthPctCoH', 1, U_PCT, W_COH),
    34: ('MaxManaFlat', 1, U_FLAT, W_CORE),
    35: ('MaxSPPct', 1, U_PCT, W_RO),
    36: ('MaxSPFlat', 1, U_FLAT, W_RO),
    37: ('MaxCoHPowerFlat', 1, U_FLAT, W_COH),
    38: ('MaxRageEnergyRunicFlat', 1, U_FLAT, W_WOW),
    39: ('CombatSkillCooldownPct', -1, U_PCT, W_EQ),
    40: ('RestorationPowerPct', 1, U_PCT, W_ALL),
    41: ('CritDamagePct', 1, U_PCT, W_CORE_COH),
    42: ('CritChanceTakenPts', -1, U_PTS, W_CORE_RO),
    43: ('HitChancePts', 1, U_PTS, W_CORE),
    44: ('AccuracyPctCoH', 1, U_PCT, W_COH),
    45: ('DebuffResistPts', 1, U_PTS, W_ALL),
    46: ('AbilityCooldownPct', -1, U_PCT, W_ALL),
    47: ('TargetedEffectDurationPct', 1, U_PCT, W_ALL),
    48: ('PetMaxHealthPct', 1, U_PCT, W_ALL),
    49: ('PetHealthRegenPct', 1, U_PCT, W_ALL),
    50: ('AbilityLinkCooldownSec', -1, U_SEC, W_ALL),
    51: ('RoStr', 1, U_FLAT, W_RO),
    52: ('RoAgi', 1, U_FLAT, W_RO),
    53: ('RoVit', 1, U_FLAT, W_RO),
    54: ('RoInt', 1, U_FLAT, W_RO),
    55: ('RoDex', 1, U_FLAT, W_RO),
    56: ('RoLuk', 1, U_FLAT, W_RO),
    64: ('BloodPact', 1, U_MECH, W_ALL),
    65: ('FocusedCommander', 1, U_MECH, W_ALL),
    66: ('RecklessSwings', 1, U_MECH, W_ALL),
    67: ('ChannelersFocus', 1, U_MECH, W_ALL),
    68: ('LockIn', 1, U_MECH, W_ALL),
    69: ('MindfulSteps', 1, U_MECH, W_ALL),
    70: ('AstralOscillation', 1, U_MECH, W_ALL),
    71: ('SpreadingMisery', 1, U_MECH, W_ALL),
    72: ('Puppetmaster', 1, U_MECH, W_ALL),
    73: ('ProtectiveInheritance', 1, U_MECH, W_ALL),
    74: ('AllForOthers', 1, U_MECH, W_ALL),
    75: ('LifeSplash', 1, U_MECH, W_ALL),
    76: ('ExchangeSuffering', 1, U_MECH, W_ALL),
    77: ('IdentitySymbiosis', 1, U_MECH, W_ALL),
}

# Server constants (MWMeta.h, MWClasses.h, MWWorlds.h)
MW_META_STAT_COUNT = 128
MAX_MW_ROLES = 5                    # roles 1-4 (MW_ROLE_UNSET 0)
MAX_MW_WORLDS = 16
MW_META_NODE_KIND_START = 0
MW_META_EDGE_SHAPE_ARC_CENTER = 2
MW_META_EDGE_SHAPE_MAX = 2
MW_META_EFFECT_KNOWN_FLAGS = 0x01
MW_META_GROUP_DEFAULT_MAX_HELD = 1


def stat_info(stat):
    """GetMWMetaStatInfo: the registry row, or None."""
    if stat >= MW_META_STAT_COUNT:
        return None
    return STAT_REGISTRY.get(stat)


# ---------------------------------------------------------------------------------------------------------------- the tables
# Column types: ('int', lo, hi) | ('float', nullable) | ('str', maxlen).  default None = NOT NULL without a default (required).
TINYINT_U = ('int', 0, 255)
SMALLINT = ('int', -32768, 32767)
SMALLINT_U = ('int', 0, 65535)
INT_U = ('int', 0, 4294967295)


def col(name, ctype, default):
    return (name, ctype, default)


# file -> (table, [columns in table order], primary key, extra columns allowed in the CSV but not written)
TABLES = [
    ('grid.csv', 'mw_meta_grid', [
        col('id', TINYINT_U, None),
        col('version', INT_U, 0),
        col('name', ('str', 48), ''),
    ], ('id',), ()),
    ('nodes.csv', 'mw_meta_node', [
        col('id', SMALLINT_U, None),
        col('kind', TINYINT_U, 1),
        col('x', SMALLINT, 0),
        col('y', SMALLINT, 0),
        col('start_role', TINYINT_U, 0),
        col('world_tag', TINYINT_U, 255),
        col('exclusive_group', SMALLINT_U, 0),
        col('cost', TINYINT_U, 1),
        col('role_mask', TINYINT_U, 0),
        col('band', TINYINT_U, 0),
        col('icon', ('str', 96), ''),
        col('name', ('str', 48), ''),
        col('flavor', ('str', 160), ''),
    ], ('id',), ()),
    ('edges.csv', 'mw_meta_edge', [
        col('a', SMALLINT_U, None),
        col('b', SMALLINT_U, None),
        col('shape', TINYINT_U, 0),
        col('cx', SMALLINT, 0),
        col('cy', SMALLINT, 0),
    ], ('a', 'b'), ()),
    ('effects.csv', 'mw_meta_node_effect', [
        col('node', SMALLINT_U, None),
        col('idx', TINYINT_U, None),
        col('stat', TINYINT_U, None),
        col('value', ('float', False), 0.0),
        col('flags', TINYINT_U, 0),
    ], ('node', 'idx'), ()),
    ('node_text.csv', 'mw_meta_node_text', [
        col('node', SMALLINT_U, None),
        col('idx', TINYINT_U, None),
        col('worlds', SMALLINT_U, 0),
        col('text', ('str', 1024), ''),
    ], ('node', 'idx'), ()),
    ('stat_text.csv', 'mw_meta_stat_text', [
        col('stat', TINYINT_U, None),
        col('worlds', SMALLINT_U, 0),
        col('name', ('str', 48), ''),
        col('format', ('str', 128), ''),
    ], ('stat', 'worlds'), ('unit', 'good')),
    ('caps.csv', 'mw_meta_cap', [
        col('stat', TINYINT_U, None),
        col('max_total', ('float', True), None),
        col('min_total', ('float', True), None),
    ], ('stat',), ()),
    ('groups.csv', 'mw_meta_group', [
        col('id', SMALLINT_U, None),
        col('max_held', TINYINT_U, 1),
        col('note', ('str', 64), ''),
    ], ('id',), ()),
]
# Required defaults: the NOT NULL columns without a default must be in the CSV; a nullable FLOAT column's default is NULL
REQUIRED = {(t[1], c[0]) for t in TABLES for c in t[2] if c[2] is None and not (c[1][0] == 'float' and c[1][1])}
NOT_TABLES = ('node_ids.csv', 'emit-report.txt', 'render_vectors.csv')
INSERT_BATCH = 200

FLOAT_DIGITS = 6                     # FLT_DIG: MySQL renders a FLOAT column with 6 significant digits (see FloatText)
INT_RE = re.compile(r'-?[0-9]+\Z')
FLOAT_RE = re.compile(r'-?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][-+]?[0-9]+)?\Z')


# ---------------------------------------------------------------------------------------------------------------- formatting
def to_f32(value):
    """The float32 the FLOAT column stores, or None when it overflows (MySQL refuses it; the server would read no number)."""
    try:
        return struct.unpack('<f', struct.pack('<f', value))[0]
    except OverflowError:
        return None


def fmt_float(value):
    """fmt's '{}' of a C++ float: the shortest text that reads back as the same float32."""
    if value == 0:
        return '-0' if math.copysign(1.0, value) < 0 else '0'
    for precision in range(1, 10):
        text = '%.*e' % (precision - 1, value)
        if to_f32(float(text)) == value:
            break
    mantissa, exponent = text.split('e')
    exponent = int(exponent)
    sign = '-' if mantissa.startswith('-') else ''
    digits = mantissa.lstrip('-').replace('.', '').rstrip('0') or '0'
    if -4 <= exponent < 16:
        if exponent >= 0:
            if len(digits) <= exponent + 1:
                return sign + digits + '0' * (exponent + 1 - len(digits))
            return sign + digits[:exponent + 1] + '.' + digits[exponent + 1:]
        return sign + '0.' + '0' * (-exponent - 1) + digits
    body = digits[0] + ('.' + digits[1:] if len(digits) > 1 else '')
    return '%s%se%s%02d' % (sign, body, '-' if exponent < 0 else '+', abs(exponent))


def meta_id_list(ids):
    """MetaIdList: the first 20 ids, then ' and N more'."""
    text = ', '.join(str(i) for i in ids[:20])
    if len(ids) > 20:
        text += ' and %d more' % (len(ids) - 20)
    return text


def sql_string(text):
    out = ["'"]
    for ch in text:
        if ch == "'":
            out.append("''")
        elif ch == '\\':
            out.append('\\\\')
        elif ch == '\n':
            out.append('\\n')
        elif ch == '\r':
            out.append('\\r')
        elif ch == '\0':
            out.append('\\0')
        elif ch == '\x1a':
            out.append('\\Z')
        else:
            out.append(ch)
    out.append("'")
    return ''.join(out)


# ---------------------------------------------------------------------------------------------------------------- reading
class Report:
    def __init__(self):
        self.schema = []        # tool and table-shape errors (our own text)
        self.errors = []        # the server's errors (its text)
        self.notes = []         # the server's notes (its text)

    def bad(self, where, text):
        self.schema.append('%s: %s' % (where, text))


def read_csv(path, report, fname):
    """[(line number, {column: text})], header, raw bytes, rows dropped for their shape; None when unreadable."""
    try:
        with open(path, 'rb') as f:
            raw = f.read()
    except OSError as e:
        report.bad(fname, 'cannot read: %s' % e)
        return None, None, None, 0
    try:
        text = raw.decode('utf-8')
    except UnicodeDecodeError as e:
        report.bad(fname, 'not UTF-8 (byte 0x%02X at offset %d)' % (raw[e.start], e.start))
        return None, None, raw, 0
    if text.startswith('\ufeff'):
        report.bad(fname, 'starts with a byte order mark (UTF-8 without BOM expected)')
        return None, None, raw, 0
    reader = csv.reader(io.StringIO(text, newline=''), delimiter='|')
    rows = []
    header = None
    dropped = 0
    blank = []                  # empty lines: refused, except at the end of the file (an editor's final newline)
    try:
        for record in reader:
            line = reader.line_num
            if header is None:
                header = record
                continue
            if record == []:
                blank.append(line)
                continue
            for b in blank:
                report.bad('%s:%d' % (fname, b), 'empty line')
            blank = []
            if len(record) != len(header):
                report.bad('%s:%d' % (fname, line), '%d fields, the header has %d' % (len(record), len(header)))
                dropped += 1
                continue
            rows.append((line, dict(zip(header, record))))
    except csv.Error as e:
        report.bad(fname, 'CSV error near line %d: %s' % (reader.line_num, e))
        return None, None, raw, 0
    if header is None:
        report.bad(fname, 'empty file (a header row is required)')
        return None, None, raw, 0
    return rows, header, raw, dropped


def parse_value(text, ctype, where, cname, report):
    """The typed value of one field, or a sentinel (raises nothing; errors go to the report)."""
    kind = ctype[0]
    if kind == 'int':
        if not INT_RE.match(text):
            report.bad(where, "%s '%s' is not an integer" % (cname, text))
            return BAD
        value = int(text)
        if value < ctype[1] or value > ctype[2]:
            report.bad(where, '%s %d is outside the column range %d-%d' % (cname, value, ctype[1], ctype[2]))
            return BAD
        return value
    if kind == 'float':
        if ctype[1] and (text == '' or text == 'NULL'):
            return None
        if not FLOAT_RE.match(text):
            report.bad(where, "%s '%s' is not a decimal number" % (cname, text))
            return BAD
        value = FloatText(text)
        if value.f32 is None or not math.isfinite(value.f32):
            # A tool/schema rule, not a server message: MySQL refuses (strict mode) or clamps the value, so the server never reads it
            report.bad(where, "%s '%s' is outside the FLOAT range (at most 3.40282e+38 either way): MySQL refuses or clamps it" % (cname, text))
            return BAD
        digits = significant_digits(text)
        if digits > FLOAT_DIGITS:
            report.bad(where, "%s '%s' needs %d significant digits, more than the %d MySQL sends for a FLOAT column "
                              "(the server would read %s); write at most %d" %
                       (cname, text, digits, FLOAT_DIGITS, '%.*g' % (FLOAT_DIGITS, value.f32), FLOAT_DIGITS))
            return BAD
        return value
    if len(text) > ctype[1]:
        report.bad(where, '%s is %d characters, the column holds at most %d: %r' %
                   (cname, len(text), ctype[1], text[:60] + ('...' if len(text) > 60 else '')))
        return BAD
    return text


def significant_digits(text):
    """The significant digits of a decimal as written: 0.5 -> 1, 12.25 -> 4, 1200000 -> 2, 1.0000001 -> 8 (0 -> 0)."""
    digits = ''.join(str(d) for d in decimal.Decimal(text).as_tuple().digits).strip('0')
    return len(digits)


class FloatText:
    """A validated decimal: its text (written as is) and its float32 (None when it overflows).

    The server reads world tables through MySQL's text protocol (Field.cpp: StringTo<float> on the row text), and MySQL renders a
    FLOAT column with 6 significant digits.  parse_value refuses any value with more than 6 significant digits, so for every value
    that gets through, the stored float32, the server's strtof of MySQL's text and to_f32(text) are the same number, and the CSV
    text is written as the SQL literal unchanged."""
    __slots__ = ('text', 'f32')

    def __init__(self, text):
        self.text = text
        self.f32 = to_f32(float(text))


BAD = object()


def load_table(csv_dir, spec, report):
    fname, table, columns, pk, extra = spec
    path = os.path.join(csv_dir, fname)
    if not os.path.isfile(path):
        report.bad(fname, 'missing (every grid table file is required; a table with no rows is a header-only file)')
        return None
    rows, header, raw, dropped = read_csv(path, report, fname)
    if rows is None:
        return None
    known = {c[0]: c for c in columns}
    ok = True
    seen = set()
    for h in header:
        if h in seen:
            report.bad(fname, "column '%s' appears twice in the header" % h)
            ok = False
        seen.add(h)
        if h not in known and h not in extra:
            report.bad(fname, "column '%s' is not a column of %s (columns: %s)" % (h, table, ', '.join(known)))
            ok = False
    for c in columns:
        if (table, c[0]) in REQUIRED and c[0] not in header:
            report.bad(fname, "required column '%s' of %s is missing (NOT NULL without a default)" % (c[0], table))
            ok = False
    if not ok:
        return None
    written = [c for c in columns if c[0] in header]
    out = []
    refused = dropped
    for line, record in rows:
        where = '%s:%d' % (fname, line)
        values = {}
        row_ok = True
        for c in columns:
            if c[0] in record:
                v = parse_value(record[c[0]], c[1], where, c[0], report)
                if v is BAD:
                    row_ok = False
                values[c[0]] = v
            else:
                d = c[2]
                values[c[0]] = FloatText(repr(d)) if isinstance(d, float) else d
        for e in extra:
            if e in record:
                v = parse_value(record[e], ('int', -128, 255), where, e, report)
                if v is BAD:
                    row_ok = False
                values[e] = v
        if row_ok:
            values['_line'] = line
            values['_where'] = where
            out.append(values)
        else:
            refused += 1
    # Primary key (the INSERT would fail on a duplicate)
    keys = {}
    for v in out:
        k = tuple(v[p] for p in pk)
        if k in keys:
            report.bad(v['_where'], 'duplicate primary key (%s) = (%s) of %s, first at line %d' %
                       (', '.join(pk), ', '.join(str(x) for x in k), table, keys[k]))
        else:
            keys[k] = v['_line']
    out.sort(key=lambda v: tuple(v[p] for p in pk))
    return {'file': fname, 'table': table, 'columns': written, 'all_columns': columns, 'pk': pk, 'rows': out, 'raw': raw,
            'refused_rows': refused}


# ---------------------------------------------------------------------------------------------------------------- checks
def check_grid(t, report):
    """The server's LoadFromDB and Validate, in their order, on the parsed tables (each list sorted by its primary key)."""
    E = report.errors
    N = report.notes
    nodes = {v['id']: v for v in t['nodes.csv']['rows']}
    grid_rows = t['grid.csv']['rows']
    grid_row = next((g for g in grid_rows if g['id'] == 1), None)

    # LoadFromDB
    present = grid_row is not None
    if nodes and not present:
        E.append("%d nodes but no mw_meta_grid row with id 1 (the grid's version)" % len(nodes))
    if nodes:
        present = True
    neighbors = {i: [] for i in nodes}
    edges = []
    for e in t['edges.csv']['rows']:
        a, b = e['a'], e['b']
        if a >= b:
            E.append('edge (%d, %d): a must be less than b' % (a, b))
            continue
        if a not in nodes or b not in nodes:
            E.append('edge (%d, %d): node %d does not exist' % (a, b, a if a not in nodes else b))
            continue
        neighbors[a].append(b)
        neighbors[b].append(a)
        edges.append(e)
    effects = {i: [] for i in nodes}
    effect_count = 0
    for f in t['effects.csv']['rows']:
        effect_count += 1
        if f['node'] not in nodes:
            E.append('effect (%d, %d): node %d does not exist' % (f['node'], f['idx'], f['node']))
            continue
        effects[f['node']].append(f)
    node_texts = []
    for x in t['node_text.csv']['rows']:
        if x['node'] not in nodes:
            E.append('node text (%d, %d): node %d does not exist' % (x['node'], x['idx'], x['node']))
            continue
        node_texts.append(x)
    stat_texts = t['stat_text.csv']['rows']
    caps = t['caps.csv']['rows']
    groups = {g['id']: {'max_held': g['max_held'], 'has_row': True} for g in t['groups.csv']['rows']}
    starts = sorted(i for i, n in nodes.items() if n['kind'] == MW_META_NODE_KIND_START)

    # Validate
    if not present:
        return {'present': False}
    if not nodes:
        E.append('a mw_meta_grid row but no nodes')
    cells = {}
    roles_with_start = set()
    used_stats = set()
    starts_with_effects = []
    names_with_pipe = []
    for i in sorted(nodes):          # the server's node map is unordered; sorted here
        n = nodes[i]
        if i == 0:
            E.append('node 0: id 0 is not a node (0 means none on the wire)')
        if n['kind'] == MW_META_NODE_KIND_START:
            if n['start_role'] == 0 or n['start_role'] >= MAX_MW_ROLES:
                E.append('node %d: a start node (kind 0) needs start_role 1-%d, has %d' % (i, MAX_MW_ROLES - 1, n['start_role']))
            else:
                roles_with_start.add(n['start_role'])
        elif n['start_role'] != 0:
            E.append('node %d: start_role %d on a node of kind %d (only a start node, kind 0, has a role)' % (i, n['start_role'], n['kind']))
        cell = (n['x'], n['y'])
        if cell in cells:
            E.append('nodes %d and %d are both at (%d, %d)' % (min(i, cells[cell]), max(i, cells[cell]), n['x'], n['y']))
        else:
            cells[cell] = i
        if n['kind'] == MW_META_NODE_KIND_START and effects[i]:
            starts_with_effects.append(i)
        if '|' in n['name']:
            names_with_pipe.append(i)
        for f in effects[i]:
            used_stats.add(f['stat'])
            if stat_info(f['stat']) is None:
                E.append('node %d: stat %d is not a registered Meta stat (1-77 but 16, 21, 23, 24, 27, 30 and 57-63)' % (i, f['stat']))
            if f['value'].f32 is None or not math.isfinite(f['value'].f32):     # mirrored; parse_value already refuses these
                E.append('node %d: stat %d has a value that is not a number' % (i, f['stat']))
            if f['flags'] & ~MW_META_EFFECT_KNOWN_FLAGS:
                E.append('node %d: stat %d has unknown flags 0x%02X' % (i, f['stat'], f['flags']))
        if n['exclusive_group'] != 0 and n['exclusive_group'] not in groups:
            groups[n['exclusive_group']] = {'max_held': MW_META_GROUP_DEFAULT_MAX_HELD, 'has_row': False}

    if nodes and not starts:
        E.append('no start node (kind 0)')

    if starts:
        seen = set(starts)
        queue = list(starts)
        while queue:
            i = queue.pop(0)
            for nx in sorted(neighbors[i]):
                if nx not in seen:
                    seen.add(nx)
                    queue.append(nx)
        unreachable = sorted(i for i in nodes if i not in seen)
        if unreachable:
            E.append('%d nodes are not reachable from any start node: %s' % (len(unreachable), meta_id_list(unreachable)))

    for e in edges:
        if e['shape'] > MW_META_EDGE_SHAPE_MAX:
            E.append('edge (%d, %d): shape %d (0 straight, 1 arc about the origin, 2 arc about cx, cy)' % (e['a'], e['b'], e['shape']))
        elif e['shape'] != MW_META_EDGE_SHAPE_ARC_CENTER and (e['cx'] != 0 or e['cy'] != 0):
            E.append('edge (%d, %d): center (%d, %d) on shape %d (only shape 2 has a center)' % (e['a'], e['b'], e['cx'], e['cy'], e['shape']))

    known_worlds = (1 << MAX_MW_WORLDS) - 1 if MAX_MW_WORLDS < 32 else 0xFFFFFFFF

    def check_worlds(worlds, where):
        if worlds & ~known_worlds:
            E.append('%s: worlds 0x%04X has bits at or past world %d (MAX_MW_WORLDS)' % (where, worlds, MAX_MW_WORLDS))

    for x in node_texts:
        check_worlds(x['worlds'], 'node text (%d, %d)' % (x['node'], x['idx']))
    stats_with_text = set()
    unregistered_texts = []
    texts_outside_worlds = []
    for s in stat_texts:
        info = stat_info(s['stat'])
        if s['stat'] == 0:
            E.append('stat text (0, 0x%04X): stat 0 is not a stat' % s['worlds'])
        elif info is None:
            unregistered_texts.append(s['stat'])
        elif s['worlds'] != 0 and (s['worlds'] & ~info[3]) != 0:
            texts_outside_worlds.append(s['stat'])
        stats_with_text.add(s['stat'])
        check_worlds(s['worlds'], 'stat text (%d, 0x%04X)' % (s['stat'], s['worlds']))
    if unregistered_texts:
        N.append('stat texts for stats the registry does not know (sent, never used until registered): %s' % meta_id_list(dedupe(unregistered_texts)))
    if texts_outside_worlds:
        N.append("stat texts naming a world outside the stat's world set (the stat does nothing there): %s" % meta_id_list(dedupe(texts_outside_worlds)))
    read_by_nothing = [s for s in sorted(used_stats) if stat_info(s) is not None and stat_info(s)[3] == 0]
    if read_by_nothing:
        N.append('effects on stats no world reads yet (registered, no read site): %s' % meta_id_list(read_by_nothing))
    without_text = [s for s in sorted(used_stats) if s not in stats_with_text]
    if without_text:
        N.append('stats used by effects with no mw_meta_stat_text row (the client shows "Meta stat <id> <value>"): %s' % meta_id_list(without_text))
    if starts_with_effects:
        N.append('start nodes with effect rows (start nodes carry no stats in the design): %s' % meta_id_list(starts_with_effects))
    if names_with_pipe:
        N.append("node names with '|' (their chat link can never validate): %s" % meta_id_list(names_with_pipe))

    for c in caps:
        stat = c['stat']
        mx, mn = c['max_total'], c['min_total']
        if stat_info(stat) is None:
            E.append('cap: stat %d is not a registered Meta stat' % stat)
        mx32 = None if mx is None else mx.f32
        mn32 = None if mn is None else mn.f32
        # Mirrored; parse_value already refuses a non-finite bound.  After its 6-digit rule, mx32 and mn32 are what the server reads
        if (mx is not None and (mx32 is None or not math.isfinite(mx32))) or (mn is not None and (mn32 is None or not math.isfinite(mn32))):
            E.append('cap: stat %d has a bound that is not a number' % stat)
        elif mx is not None and mn is not None and mn32 > mx32:
            E.append('cap: stat %d has min_total %s above max_total %s' % (stat, fmt_float(mn32), fmt_float(mx32)))

    without_row = []
    for gid in sorted(groups):
        g = groups[gid]
        if gid == 0:
            E.append('group 0: id 0 means no group')
        if g['has_row'] and g['max_held'] == 0:
            E.append('group %d: max_held 0 (at least 1)' % gid)
        if not g['has_row']:
            without_row.append(gid)
    if without_row:
        N.append('exclusive groups with no mw_meta_group row hold at most %d node: %s' %
                 (MW_META_GROUP_DEFAULT_MAX_HELD, ', '.join(str(g) for g in without_row)))

    missing = [str(r) for r in range(1, MAX_MW_ROLES) if r not in roles_with_start]
    if nodes and missing:
        N.append('no start node for role %s: a character of that role has no entry point' % ', '.join(missing))

    return {'present': True, 'grid': grid_row, 'nodes': nodes, 'starts': starts, 'edge_count': len(t['edges.csv']['rows']),
            'effect_count': effect_count, 'caps': len(caps), 'groups': len(groups), 'node_texts': len(node_texts),
            'stat_texts': len(stat_texts)}


def dedupe(ids):
    """std::unique on a list sorted by stat: drop consecutive repeats."""
    out = []
    for i in ids:
        if not out or out[-1] != i:
            out.append(i)
    return out


def check_tool_rules(t, csv_dir, report):
    """Rules of this tool, not of the server: the grid row, stat_text unit/good against the registry, node_ids.csv."""
    grid_rows = t['grid.csv']['rows']
    if len(grid_rows) != 1 or grid_rows[0]['id'] != 1:
        report.bad('grid.csv', 'must have exactly one row, with id 1 (has %d row(s), ids %s)' %
                   (len(grid_rows), ', '.join(str(g['id']) for g in grid_rows) or '-'))
    for s in t['stat_text.csv']['rows']:
        info = stat_info(s['stat'])
        want_unit = info[2] if info else U_UNKNOWN
        want_good = info[1] if info else 0
        what = ('registry %s' % info[0]) if info else 'not a registered stat'
        if 'unit' in s and s['unit'] != want_unit:
            report.bad(s['_where'], 'stat %d unit %d does not match the registry (%s: unit %d, what the wire sends)' %
                       (s['stat'], s['unit'], what, want_unit))
        if 'good' in s and s['good'] != want_good:
            report.bad(s['_where'], 'stat %d good %d does not match the registry (%s: good %d, what the wire sends)' %
                       (s['stat'], s['good'], what, want_good))
    path = os.path.join(csv_dir, 'node_ids.csv')
    if os.path.isfile(path):
        rows, header, _, _ = read_csv(path, report, 'node_ids.csv')
        if rows is None:
            return
        if 'id' not in header or 'retired_version' not in header:
            report.bad('node_ids.csv', 'needs the columns id and retired_version')
            return
        active = {}
        retired = {}
        for line, r in rows:
            where = 'node_ids.csv:%d' % line
            if not INT_RE.match(r['id']):
                report.bad(where, "id '%s' is not an integer" % r['id'])
                continue
            i = int(r['id'])
            if i in active or i in retired:
                report.bad(where, 'id %d appears twice (ids are never reused)' % i)
                continue
            (retired if r['retired_version'] != '' else active)[i] = line
        if t['nodes.csv']['refused_rows']:
            return      # a refused nodes.csv row is missing from the rows: comparing would report its id as "not in nodes.csv"
        node_ids = {v['id'] for v in t['nodes.csv']['rows']}
        for i in sorted(node_ids):
            if i in retired:
                report.bad('nodes.csv', 'node %d is retired in node_ids.csv (line %d): a retired id is never reused' % (i, retired[i]))
            elif i not in active:
                report.bad('nodes.csv', 'node %d is not in node_ids.csv' % i)
        for i in sorted(active):
            if i not in node_ids:
                report.bad('node_ids.csv', 'id %d is active (no retired_version, line %d) but not in nodes.csv' % (i, active[i]))


# ---------------------------------------------------------------------------------------------------------------- writing
def render_value(v, ctype):
    if v is None:
        return 'NULL'
    if ctype[0] == 'int':
        return str(v)
    if ctype[0] == 'float':
        return v.text
    return sql_string(v)


def comment_text(text):
    """Text safe inside a -- comment line: control characters (a newline in a quoted CSV field) as \\xNN."""
    return ''.join('\\x%02X' % ord(ch) if ord(ch) < 0x20 or ord(ch) == 0x7F else ch for ch in text)


def build_sql(t, digest, file_digests, summary):
    grid = t['grid.csv']['rows'][0]
    lines = []
    lines.append('-- MergedWorlds Meta grid: one whole-replace world file, written by data/sql/mw/meta/%s from the grid CSVs. Do not edit: regenerate.' % TOOL)
    lines.append("-- grid version %d, name %s" % (grid['version'], sql_string(grid['name'])))
    lines.append('-- source sha256 %s (over each table file: its name, a NUL, its bytes, in the order below)' % digest)
    for spec in TABLES:
        tb = t[spec[0]]
        lines.append('--   %-14s -> %-20s %5d rows  sha256 %s' % (spec[0], tb['table'], len(tb['rows']), file_digests[spec[0]]))
    lines.append('-- validator: %s' % comment_text(summary))
    lines.append('-- Every grid table is emptied and refilled in one transaction; running this file again leaves the same contents.')
    lines.append('')
    lines.append('SET NAMES utf8mb4;')
    lines.append('START TRANSACTION;')
    lines.append('')
    for spec in reversed(TABLES):
        lines.append('DELETE FROM `%s`;' % spec[1])
    for spec in TABLES:
        tb = t[spec[0]]
        rows = tb['rows']
        if not rows:
            continue
        cols = tb['columns']
        head = 'INSERT INTO `%s` (%s) VALUES' % (tb['table'], ', '.join('`%s`' % c[0] for c in cols))
        for start in range(0, len(rows), INSERT_BATCH):
            chunk = rows[start:start + INSERT_BATCH]
            lines.append('')
            lines.append(head)
            for k, r in enumerate(chunk):
                vals = ', '.join(render_value(r[c[0]], c[1]) for c in cols)
                lines.append('(%s)%s' % (vals, ';' if k == len(chunk) - 1 else ','))
    lines.append('')
    lines.append('COMMIT;')
    lines.append('')
    return '\n'.join(lines).encode('utf-8')


def summary_line(g, errors):
    """MWMetaGrid::Summary."""
    if not g.get('present'):
        return 'no grid (no mw_meta_grid row, no nodes)'
    by_role = {}
    for i in g['starts']:
        r = g['nodes'][i]['start_role']
        by_role[r] = by_role.get(r, 0) + 1
    roles = ' '.join('%d%s' % (r, ('x%d' % c) if c > 1 else '') for r, c in sorted(by_role.items()))
    grid = g['grid'] or {'version': 0, 'name': ''}
    return "grid v%d '%s': %d nodes, %d start nodes (roles %s), %d edges, %d effects, %d caps, %d groups, %d node texts, %d stat texts: %s" % (
        grid['version'], grid['name'], len(g['nodes']), len(g['starts']), roles or '-', g['edge_count'], g['effect_count'], g['caps'],
        g['groups'], g['node_texts'], g['stat_texts'], 'valid' if not errors else '%d errors' % len(errors))


def main(argv):
    ap = argparse.ArgumentParser(description='MergedWorlds Meta grid CSVs -> one whole-replace world SQL file.')
    ap.add_argument('csv_dir', help='the directory with grid.csv, nodes.csv, edges.csv, effects.csv, node_text.csv, stat_text.csv, caps.csv, groups.csv')
    ap.add_argument('--out', help='the SQL file to write (omit: validate only)')
    ap.add_argument('--strict', action='store_true', help="refuse on the server's notes too (the server itself only logs them)")
    args = ap.parse_args(argv)
    for stream in (sys.stdout, sys.stderr):     # names and texts may be any Unicode; a Windows console or pipe is not UTF-8 by default
        try:
            stream.reconfigure(encoding='utf-8', errors='backslashreplace')
        except (AttributeError, ValueError):
            pass

    if not os.path.isdir(args.csv_dir):
        print('%s: %s is not a directory' % (TOOL, args.csv_dir), file=sys.stderr)
        return 2
    report = Report()
    t = {}
    for spec in TABLES:
        t[spec[0]] = load_table(args.csv_dir, spec, report)
    g = {'present': False}
    skipped = False
    if all(t[s[0]] is not None for s in TABLES):
        # A row refused for its shape (a bad value, a duplicate key) would only show again as a server error (an edge to a node that
        # was not read), so the server's rules run only on tables that read cleanly.  The tool's own rules do not block them
        load_errors = len(report.schema)
        check_tool_rules(t, args.csv_dir, report)
        if load_errors:
            skipped = True
        else:
            g = check_grid(t, report)
    else:
        skipped = True

    for line in report.schema:
        print('%s error: %s' % (TOOL, line))
    for line in report.errors:
        print('Meta Progression grid error: %s' % line)
    for line in report.notes:
        print('Meta Progression grid: %s' % line)
    if skipped:
        print("%s: the server's rules were not run (fix the errors above first)" % TOOL)
    if g.get('present'):
        summary = summary_line(g, report.errors)
        print('Meta Progression: %s' % summary)

    refused = len(report.schema) + len(report.errors) + (len(report.notes) if args.strict else 0)
    if refused:
        print('%s: REFUSED: %d schema/tool error(s), %d server error(s), %d server note(s)%s; nothing written' %
              (TOOL, len(report.schema), len(report.errors), len(report.notes), ' (--strict: notes refuse)' if args.strict else ''))
        return 1

    file_digests = {}
    whole = hashlib.sha256()
    for spec in TABLES:
        raw = t[spec[0]]['raw']
        file_digests[spec[0]] = hashlib.sha256(raw).hexdigest()[:16]
        whole.update(spec[0].encode('ascii') + b'\0' + raw)
    digest = whole.hexdigest()
    counts = ', '.join('%s %d' % (t[s[0]]['table'], len(t[s[0]]['rows'])) for s in TABLES)
    if not args.out:
        print('%s: valid (%s); source sha256 %s; no --out, nothing written' % (TOOL, counts, digest))
        return 0
    data = build_sql(t, digest, file_digests, summary)
    out = os.path.abspath(args.out)
    tmp = out + '.tmp'
    try:
        with open(tmp, 'wb') as f:
            f.write(data)
        os.replace(tmp, out)
    except OSError as e:
        print('%s: cannot write %s: %s' % (TOOL, out, e), file=sys.stderr)
        try:
            os.remove(tmp)
        except OSError:
            pass
        return 2
    print('%s: wrote %s (%d bytes, sha256 %s): %s; source sha256 %s' %
          (TOOL, args.out, len(data), hashlib.sha256(data).hexdigest(), counts, digest))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
