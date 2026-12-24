#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# mutate.sh CC - every mutation in mutations.txt, each in its own copy of
# user/execstub (the working tree is never touched), must make the host test
# fail: built, run with a time limit, and caught by a failed check (or a
# crash, or the limit). At most MUTATE_JOBS (default 4) at once. As
# glibc/test/mutate.sh.
set -u
CC=${1:-clang}
HERE=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
python3 - "$HERE/test/mutations.txt" "$WORK" <<'PY'
import sys, os
src, work = sys.argv[1:]
blocks, cur, part = [], None, None
for line in open(src).read().split('\n'):
    if line.startswith('#'):
        continue
    if line.startswith('== '):
        name, f = line[3:].split()
        cur = {'name': name, 'file': f, 'find': [], 'replace': []}
        blocks.append(cur)
        part = None
    elif line in ('-- find', '-- replace'):
        part = line[3:]
    elif cur is not None and part is not None:
        cur[part].append(line)
for i, b in enumerate(blocks):
    for k in ('find', 'replace'):
        while b[k] and b[k][-1] == '':
            b[k].pop()
    d = os.path.join(work, '%03d' % i)
    os.makedirs(d)
    open(os.path.join(d, 'name'), 'w').write(b['name'])
    open(os.path.join(d, 'file'), 'w').write(b['file'])
    open(os.path.join(d, 'find'), 'w').write('\n'.join(b['find']))
    open(os.path.join(d, 'replace'), 'w').write('\n'.join(b['replace']))
PY
one() {
    d=$1
    name=$(cat "$d/name")
    mkdir -p "$d/x/user" "$d/x/kernel"; cp -r "$HERE" "$d/x/user/execstub"; cp -r "$HERE/../../kernel/elf" "$HERE/../../kernel/include" "$d/x/kernel/"
    rm -rf "$d/x/user/execstub/test/build"
    if ! python3 - "$d/x/user/execstub/$(cat "$d/file")" "$d/find" "$d/replace" <<'PY'
import sys
p, a, b = sys.argv[1:]
s, a, b = open(p).read(), open(a).read(), open(b).read()
if s.count(a) != 1:
    sys.exit(1)
open(p, 'w').write(s.replace(a, b))
PY
    then
        echo "STALE    $name: text not found once" > "$d/res"
    elif ! make -s -C "$d/x/user/execstub/test" CC="$CC" WARN=-w build/plain/test-execlay > "$d/build.log" 2>&1; then
        echo "STALE    $name: does not build" > "$d/res"
    elif (cd "$d/x/user/execstub/test" && timeout 120 build/plain/test-execlay 50) > "$d/out" 2>&1; then
        echo "SURVIVED $name" > "$d/res"
    else
        echo "caught   $name: $(grep -E 'test-execlay: .*failed' "$d/out" | grep -v ' 0 failed' | head -1 | cut -c1-110)" > "$d/res"
    fi
    rm -rf "$d/x"
}
n=0
for d in "$WORK"/[0-9]*; do
    one "$d" &
    n=$((n + 1))
    if [ $((n % ${MUTATE_JOBS:-4})) -eq 0 ]; then
        wait
    fi
done
wait
bad=0
for d in "$WORK"/[0-9]*; do
    cat "$d/res"
    grep -q '^caught' "$d/res" || bad=$((bad + 1))
done
n=$(ls -d "$WORK"/[0-9]* | wc -l)
echo "mutate: $((n - bad)) of $n caught"
[ "$bad" -eq 0 ]
