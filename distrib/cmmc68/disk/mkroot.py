#!/usr/bin/env python3
#	$NetBSD$
#
# mkroot.py -- the root file system of the SCSI disk (see Makefile)
#
# Reads what "build.sh distribution" installed (DESTDIR and its
# METALOG), applies the rules of "select", and makes
#
#   work/        the tree: programs stripped, hard links kept
#   root.spec    owners and modes, for makefs
#   root.fs      the file system (FFS, big endian)
#   report.txt   what is in, what is out and why
#
# On top of the installed tree, in this order: the programs that
# rebuild.sh built again, the programs from outside the tree
# (extra.list), and the files of etc/ (etc.perms has their modes).
#
# A program is left out whatever the rules say when its text, data
# and bss do not leave it HEAP_MIN of the machine's user address
# space: it could not run.

import argparse
import fnmatch
import os
import re
import shutil
import struct
import subprocess
import sys

HEAP_MIN = 1024 * 1024
STACK_MAX = 1024 * 1024         # MAXSSIZ in <machine/vmparam.h>


def unvis(s):
    return re.sub(r'\\([0-7]{3})', lambda m: chr(int(m.group(1), 8)), s)


def define(path, name):
    for line in open(path):
        m = re.match(r'#define\s+%s\s+(0x[0-9A-Fa-f]+|\d+)' % name, line)
        if m:
            return int(m.group(1), 0)
    sys.exit('mkroot.py: no %s in %s' % (name, path))


def elf_span(path):
    """Bytes of address space a static program takes, or None."""
    with open(path, 'rb') as f:
        h = f.read(52)
        if len(h) < 52 or h[:4] != b'\x7fELF' or h[4] != 1 or h[5] != 2:
            return None
        e_type, = struct.unpack_from('>H', h, 16)
        if e_type != 2:
            return None
        phoff, = struct.unpack_from('>I', h, 28)
        phentsize, phnum = struct.unpack_from('>HH', h, 42)
        f.seek(phoff)
        end = 0
        for _ in range(phnum):
            p = f.read(phentsize)
            p_type, _, vaddr, _, _, memsz = struct.unpack_from('>6I', p)
            if p_type == 1:
                end = max(end, vaddr + memsz)
        return end


def read_rules(path):
    rules = []
    for n, line in enumerate(open(path), 1):
        line = line.split('#')[0].rstrip()
        if not line:
            continue
        m = re.match(r'([-+])\s+(\S+)\s*(.*)', line)
        if not m:
            sys.exit('%s:%d: not a rule' % (path, n))
        rules.append((m.group(1) == '+', m.group(2), m.group(3)))
    return rules


def main():
    ap = argparse.ArgumentParser()
    for a in ('destdir', 'src', 'obj', 'devices', 'extra', 'rebuilt',
              'strip', 'size', 'makefs', 'memh'):
        ap.add_argument('--' + a, required=True)
    ap.add_argument('--free', type=int, default=64)
    ap.add_argument('--rootsize', type=int, default=0)
    a = ap.parse_args()

    user_end = define(a.memh, 'CMMC68_USER_END')
    limit = user_end - STACK_MAX - HEAP_MIN
    rules = read_rules(os.path.join(a.src, 'select'))
    work = os.path.join(a.obj, 'work')
    if os.path.exists(work):
        shutil.rmtree(work)
    os.makedirs(work)

    # ---- what the distribution installed, by the rules ----
    spec = {}                   # path -> spec line
    order = []
    out_rule = {}               # reason -> [paths]
    out_size = []               # (path, span)
    inodes = {}                 # (dev, ino) in DESTDIR -> path in work
    programs = []               # (span, path) of what is in
    to_strip = []
    nfiles = nbytes = 0
    for line in open(os.path.join(a.destdir, 'METALOG.sanitised')):
        f = line.split()
        path = unvis(f[0])
        rel = path[2:] if path.startswith('./') else path
        kind = [x for x in f if x.startswith('type=')][0][5:]
        verdict, reason = True, ''
        for include, pat, why in rules:
            if fnmatch.fnmatchcase(rel, pat) or \
               fnmatch.fnmatchcase(rel, pat + '/*'):
                verdict, reason = include, why
        if not verdict:
            if kind != 'dir':
                out_rule.setdefault(reason, []).append(rel)
            continue
        src = os.path.join(a.destdir, rel)
        dst = os.path.join(work, rel)
        if kind == 'dir':
            os.makedirs(dst, exist_ok=True)
        elif kind == 'link':
            target = [x for x in f if x.startswith('link=')][0][5:]
            os.symlink(unvis(target), dst)
        elif kind == 'file':
            st = os.lstat(src)
            key = (st.st_dev, st.st_ino)
            if key in inodes:
                if inodes[key] is None:         # too big, as its twin
                    out_size.append((rel, 0))
                    continue
                os.link(inodes[key], dst)
            else:
                span = elf_span(src)
                if span is not None and span > limit:
                    out_size.append((rel, span))
                    inodes[key] = None
                    continue
                shutil.copyfile(src, dst)
                os.chmod(dst, 0o755 if span is not None else 0o644)
                inodes[key] = dst
                nbytes += st.st_size
                if span is not None:
                    programs.append((span, rel))
                    to_strip.append(dst)
            nfiles += 1
        else:
            sys.exit('mkroot.py: %s: type %s' % (path, kind))
        # the sizes and checksums are those of the unstripped files
        spec[rel] = ' '.join(x for x in f if not re.match(
            r'(size|time|sha\d+|md5|cksum|rmd160)=', x)) + '\n'
        order.append(rel)

    def add(rel, src, mode, owner='root', group='wheel'):
        dst = os.path.join(work, rel)
        d = os.path.dirname(rel)
        while d and d not in spec:
            os.makedirs(os.path.join(work, d), exist_ok=True)
            spec[d] = './%s type=dir uname=root gname=wheel mode=0755\n' % d
            order.append(d)
            d = os.path.dirname(d)
        if os.path.lexists(dst):
            # every name of the file it replaces gets the new one
            st = os.lstat(dst)
            twins = [p for p in order if p != rel and
                     os.path.lexists(os.path.join(work, p)) and
                     not os.path.islink(os.path.join(work, p)) and
                     os.path.isfile(os.path.join(work, p)) and
                     os.lstat(os.path.join(work, p)).st_ino == st.st_ino] \
                if st.st_nlink > 1 else []
            os.unlink(dst)
        else:
            twins = []
        shutil.copyfile(src, dst)
        os.chmod(dst, mode | 0o200)     # the mode that counts is the spec's
        for t in twins:
            os.unlink(os.path.join(work, t))
            os.link(dst, os.path.join(work, t))
        if rel not in spec:
            order.append(rel)
            spec[rel] = './%s type=file uname=%s gname=%s mode=%04o\n' % (
                rel, owner, group, mode)
        else:
            spec[rel] = re.sub(r'mode=\d+', 'mode=%04o' % mode, spec[rel])
            spec[rel] = re.sub(r'uname=\S+', 'uname=' + owner, spec[rel])
            spec[rel] = re.sub(r'gname=\S+', 'gname=' + group, spec[rel])
        return dst

    # ---- programs built again, and from outside the tree ----
    rebuilt = []
    for lst, base in ((os.path.join(a.rebuilt, 'install'), ''),
                      (os.path.join(a.src, 'extra.list'), a.extra)):
        if not os.path.exists(lst):
            continue
        for line in open(lst):
            line = line.split('#')[0].split()
            if not line:
                continue
            src = os.path.join(base, line[0])
            rel = line[1]
            mode = int(line[2], 8) if len(line) > 2 else 0o555
            owner = line[3] if len(line) > 3 else 'root'
            group = line[4] if len(line) > 4 else 'wheel'
            if not os.path.exists(src):
                if base:
                    continue            # extra sources not fetched
                sys.exit('mkroot.py: %s is missing' % src)
            old = os.path.join(a.destdir, rel)
            before = elf_span(old) if os.path.exists(old) else None
            dst = add(rel, src, mode, owner, group)
            span = elf_span(dst)
            if span is not None:
                to_strip.append(dst)
                programs[:] = [p for p in programs if p[1] != rel]
                programs.append((span, rel))
            rebuilt.append((rel, before, span, bool(base)))

    to_strip = sorted(set(os.path.realpath(p) for p in to_strip
                          if os.path.exists(p)))
    for i in range(0, len(to_strip), 200):
        if subprocess.call([a.strip] + to_strip[i:i + 200]) != 0:
            for p in to_strip[i:i + 200]:
                if subprocess.call([a.strip, p]) != 0:
                    sys.stderr.write('mkroot.py: %s is not stripped\n' % p)

    # ---- the files of etc/ ----
    perms = {}
    for line in open(os.path.join(a.src, 'etc.perms')):
        line = line.split('#')[0].split()
        if line:
            perms[line[0]] = (int(line[1], 8), line[2], line[3])
    etc = os.path.join(a.src, 'etc')
    for d, _, files in sorted(os.walk(etc)):
        for name in sorted(files):
            src = os.path.join(d, name)
            rel = os.path.relpath(src, etc)
            mode, owner, group = perms.get(rel, (0o644, 'root', 'wheel'))
            add(rel, src, mode, owner, group)
    for rel, (mode, owner, group) in perms.items():
        if rel.endswith('/'):           # a directory to make
            rel = rel.rstrip('/')
            os.makedirs(os.path.join(work, rel), exist_ok=True)
            if rel not in spec:
                order.append(rel)
            spec[rel] = './%s type=dir uname=%s gname=%s mode=%04o\n' % (
                rel, owner, group, mode)

    # ---- device nodes ----
    devices = [l for l in open(a.devices) if l.strip()]

    with open(os.path.join(a.obj, 'root.spec'), 'w') as f:
        for rel in sorted(order):
            line = spec[rel]
            # METALOG gives symbolic links no owner (the sets' own
            # specs have a default); without one makefs takes the
            # builder's.
            if 'uname=' not in line:
                line = line.rstrip('\n') + ' uname=root gname=wheel\n'
            f.write(line)
        f.writelines(devices)

    # ---- the file system ----
    used = 0
    seen = set()
    for d, dirs, files in os.walk(work):
        used += 1024 * (len(dirs) + 1)
        for name in files:
            st = os.lstat(os.path.join(d, name))
            if st.st_ino in seen:
                continue
            seen.add(st.st_ino)
            used += (st.st_size + 1023) // 1024 * 1024 + 256
    image = os.path.join(a.obj, 'root.fs')
    cmd = a.makefs.split() + [
        '-t', 'ffs', '-B', 'be', '-x', '-F', os.path.join(a.obj, 'root.spec'),
        '-N', os.path.join(work, 'etc'), '-f', '4000'] + (
            ['-s', str(a.rootsize)] if a.rootsize else
            ['-b', '%dm' % a.free]) + [
        '-o', 'version=1,bsize=8192,fsize=1024,optimization=space',
        image, work]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       universal_newlines=True)
    if r.returncode != 0:
        sys.stderr.write(r.stdout[-3000:])
        sys.exit('mkroot.py: makefs failed')
    size = os.path.getsize(image)

    # ---- the report ----
    mb = lambda n: '%.1f MB' % (n / 1048576.0)
    with open(os.path.join(a.obj, 'report.txt'), 'w') as f:
        w = f.write
        w('The root for a SCSI disk: what is in and what is out\n')
        w('====================================================\n\n')
        w('File system: %s, of which %s are used\n' % (mb(size), mb(used)))
        w('Files: %d, of which %d are programs\n' % (len(seen),
                                                     len(programs)))
        w('A program has %s of address space: %s for the user, less '
          '%s of stack\nand %s of heap at the least.\n\n' % (
              mb(limit), mb(user_end), mb(STACK_MAX), mb(HEAP_MIN)))
        w('Out: cannot run in that address space\n')
        w('-------------------------------------\n')
        for rel, span in out_size:
            w('  %-34s %s\n' % (rel, mb(span) if span else '(the same file)'))
        if not out_size:
            w('  (nothing)\n')
        w('\nOut: by the rules of "select"\n')
        w('-----------------------------\n')
        for reason, paths in sorted(out_rule.items(),
                                    key=lambda kv: -len(kv[1])):
            progs = [p for p in paths if re.match(
                r'(usr/)?(s?bin|libexec|games)/[^/]+$', p)]
            w('%s: %d files\n' % (reason or '(no reason given)', len(paths)))
            if progs:
                line = '   '
                for p in sorted(progs):
                    p = os.path.basename(p)
                    if len(line) + len(p) > 76:
                        w(line + '\n')
                        line = '   '
                    line += ' ' + p
                w(line + '\n')
        w('\nBuilt again here, or from outside the tree\n')
        w('------------------------------------------\n')
        for rel, before, span, extra in rebuilt:
            w('  %-34s %9s  %s\n' % (
                rel, mb(span) if span else '',
                'not in NetBSD' if extra else
                '(was %s)' % mb(before) if before else 'new'))
        w('\nIn: the programs, largest first (address space)\n')
        w('-----------------------------------------------\n')
        for span, rel in sorted(programs, reverse=True):
            w('  %7.2f MB  %s\n' % (span / 1048576.0, rel))
    print('root.fs: %s, %s used, %d files, %d programs; %d left out for '
          'their size, %d by rule' % (mb(size), mb(used), len(seen),
                                      len(programs), len(out_size),
                                      sum(len(v) for v in out_rule.values())))


if __name__ == '__main__':
    main()
