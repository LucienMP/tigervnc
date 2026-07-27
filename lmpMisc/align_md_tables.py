#!/usr/bin/env python3
"""Align the columns of every GitHub-flavored markdown table in a file,
in place. A table = a row starting with '|', whose next line is a separator
(cells of only -, :, space). Padding is added to the raw source so the pipes
line up; rendered output is unchanged. Colon alignment markers are preserved."""
import sys, re

SEP_CELL = re.compile(r'^\s*:?-+:?\s*$')

def is_pipe_row(line):
    return line.lstrip().startswith('|')

def is_sep_row(line):
    cells = split_row(line)
    return len(cells) > 0 and all(SEP_CELL.match(c) for c in cells)

def split_row(line):
    s = line.strip()
    if s.startswith('|'): s = s[1:]
    if s.endswith('|'):   s = s[:-1]
    return [c.strip() for c in s.split('|')]

def align_marker(cell):
    c = cell.strip()
    left = c.startswith(':'); right = c.endswith(':')
    if left and right: return 'c'
    if right: return 'r'
    if left: return 'l'
    return None  # default (left, no colon)

def fmt_table(rows):
    # rows: list of (orig_index, cells); second logical row is the separator
    header = rows[0][1]
    seprow = rows[1][1]
    data   = [r[1] for r in rows[2:]]
    ncol = max(len(header), len(seprow), *([len(d) for d in data] or [0]))
    def pad(cells): return cells + [''] * (ncol - len(cells))
    header = pad(header); seprow = pad(seprow)
    data = [pad(d) for d in data]
    aligns = [align_marker(seprow[i]) for i in range(ncol)]
    widths = [len(header[i]) for i in range(ncol)]
    for d in data:
        for i in range(ncol):
            widths[i] = max(widths[i], len(d[i]))
    widths = [max(w, 3) for w in widths]  # room for '---'

    def fmt_row(cells):
        out = []
        for i in range(ncol):
            a = aligns[i]; w = widths[i]; v = cells[i]
            if a == 'r':   out.append(v.rjust(w))
            elif a == 'c': out.append(v.center(w))
            else:          out.append(v.ljust(w))
        return '| ' + ' | '.join(out) + ' |'

    def fmt_sep():
        out = []
        for i in range(ncol):
            a = aligns[i]; w = widths[i]
            if a == 'c':   out.append(':' + '-' * (w - 2) + ':')
            elif a == 'r': out.append('-' * (w - 1) + ':')
            elif a == 'l': out.append(':' + '-' * (w - 1))
            else:          out.append('-' * w)
        return '| ' + ' | '.join(out) + ' |'

    lines = [fmt_row(header), fmt_sep()] + [fmt_row(d) for d in data]
    return lines

def process(text):
    lines = text.split('\n')
    out = []
    i = 0
    n = len(lines)
    while i < n:
        if is_pipe_row(lines[i]) and i + 1 < n and is_pipe_row(lines[i+1]) and is_sep_row(lines[i+1]):
            j = i
            block = []
            while j < n and is_pipe_row(lines[j]):
                block.append((j, split_row(lines[j])))
                j += 1
            out.extend(fmt_table(block))
            i = j
        else:
            out.append(lines[i])
            i += 1
    return '\n'.join(out)

if __name__ == '__main__':
    path = sys.argv[1]
    with open(path) as f:
        src = f.read()
    new = process(src)
    with open(path, 'w') as f:
        f.write(new)
    print(f"aligned tables in {path}")
