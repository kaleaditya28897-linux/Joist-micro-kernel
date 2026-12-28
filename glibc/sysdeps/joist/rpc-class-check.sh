#!/bin/sh
# rpc-class.def against what MIG generated, and against the document.
# Copyright (C) 2026 Aditya Kale.
# This file is part of the GNU C Library.
#
# The GNU C Library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# The GNU C Library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with the GNU C Library; if not, see
# <https://www.gnu.org/licenses/>.

# usage: rpc-class-check.sh rpc-class.def [DIR...]
#
# Fails (exit 1, a line for each fault) unless
#   - every line of the table is well formed, the lines are in the order
#     of the ids and then of the names, no routine has two lines, the
#     lines of one id have one class, and a condition is named for the
#     conditional ones and for no other;
#   - with DIRs (the object directories of glibc's hurd/ and mach/): every
#     routine with a stub there (RPC_*.c, as MIG's Joist mode writes them)
#     has a line, every line a stub, and the line's id is the stub's (a
#     stub joistmig does not carry sends nothing and has no id to compare);
#   - with JOIST_RPC_DOC (docs/rpc-idempotency.md): every RPC of the
#     document's table has a line with the document's class.
# Unclassified is a build error (docs/rpc-idempotency.md): glibc's build
# runs this before it compiles joist-recover.c (sysdeps/joist/Makefile),
# and glibc/test's `make check' runs it for the table and the document.

set -u
LC_ALL=C; export LC_ALL
[ $# -ge 1 ] || { echo "usage: $0 rpc-class.def [DIR...]" >&2; exit 2; }
def=$1; shift
[ -r "$def" ] || { echo "rpc-class-check: cannot read $def" >&2; exit 2; }

gen=
if [ $# -gt 0 ]; then
  gen=$(for d in "$@"; do
	  [ -d "$d" ] || { echo "rpc-class-check: no directory $d" >&2; exit 2; }
	  for f in "$d"/RPC_*.c; do
	    [ -f "$f" ] || continue
	    awk '
	      /^\/\* (Simple)?Routine [A-Za-z0-9_]+ \*\/$/ && name == "" { name = $3 }
	      /jm_m\.r\[0\] = [0-9]+;/ && id == "" {
		id = $0; sub(/.*jm_m\.r\[0\] = /, "", id); sub(/;.*/, "", id) }
	      END { if (name == "") { print "? " FILENAME; exit }
		    print "G " name " " (id == "" ? "-" : id) }' "$f"
	  done
	done) || exit 2
  if [ -z "$gen" ]; then
    echo "rpc-class-check: no RPC_*.c in $*: nothing was generated" >&2
    exit 1
  fi
fi

doc=
if [ -n "${JOIST_RPC_DOC-}" ]; then
  [ -r "$JOIST_RPC_DOC" ] || {
    echo "rpc-class-check: cannot read $JOIST_RPC_DOC" >&2; exit 2; }
  # The rows under "## Table": | `a`, `b` | server | count | class | note |
  doc=$(awk -F'|' '
    /^## / { on = ($0 == "## Table") }
    on && /^\| *`/ {
      cls = $5; gsub(/^ +| +$/, "", cls)
      n = split($2, w, "`")
      for (i = 2; i <= n; i += 2) print "D " w[i] " " cls
    }' "$JOIST_RPC_DOC")
  if [ -z "$doc" ]; then
    echo "rpc-class-check: no table in $JOIST_RPC_DOC" >&2
    exit 1
  fi
fi

out=$({ grep -n '' "$def" | sed 's/^\([0-9]*\):/T \1 /'
  [ -z "$gen" ] || printf '%s\n' "$gen"
  [ -z "$doc" ] || printf '%s\n' "$doc"
} | awk -v def="$def" -v havegen="${gen:+1}" '
function fault (s) { print "rpc-class-check: " s; bad = 1 }
$1 == "T" {
  line = $0; sub(/^T [0-9]+ ?/, "", line)
  if (incomment) { if (line ~ /\*\//) incomment = 0; next }
  if (line ~ /^\/\*/) { if (line !~ /\*\//) incomment = 1; next }
  if (line == "") next
  if (line !~ /^JOIST_RPC \([A-Za-z_][A-Za-z0-9_]*, [0-9]+, (IDEMPOTENT|CONDITIONAL|NON_IDEMPOTENT|NA), (NONE|OFFSET_RESTORED|NOT_APPEND|ARGS)\)$/) {
    fault(def ":" $2 ": malformed: " line); next
  }
  split(line, w, /[(), ]+/)
  name = w[2]; id = w[3] + 0; cls = w[4]; cond = w[5]
  if (name in tid) fault(def ":" $2 ": " name " has a line already")
  if ((cls == "CONDITIONAL") != (cond != "NONE"))
    fault(def ":" $2 ": " name ": a condition goes with CONDITIONAL and with nothing else")
  if (nlines > 0 && (id < lastid || (id == lastid && name <= lastname)))
    fault(def ":" $2 ": " name " is out of order (by id, then by name)")
  if (id in idcls && idcls[id] != cls " " cond)
    fault(def ":" $2 ": " name " and " idname[id] " are one RPC (id " id ") with two classes")
  idcls[id] = cls " " cond; idname[id] = name
  tid[name] = id; tcls[name] = cls; lastid = id; lastname = name; nlines++
  next
}
$1 == "?" { fault("no routine found in " $2); next }
$1 == "G" { gid[$2] = $3; ngen++; next }
$1 == "D" {
  name = $2; c = $0; sub(/^D [^ ]+ /, "", c)
  want = c == "idempotent" ? "IDEMPOTENT" : c == "conditional" ? "CONDITIONAL" \
       : c == "non-idempotent" ? "NON_IDEMPOTENT" \
       : c == "n/a (not restartable)" ? "NA" : ""
  ndoc++
  if (want == "") fault("the document classes " name " as \"" c "\", which is no class")
  else if (!(name in tcls)) fault("the document classes " name ", which has no line in " def)
  else if (tcls[name] != want)
    fault(name ": " tcls[name] " in " def ", " want " in the document")
  next
}
END {
  if (nlines == 0) fault(def ": no line")
  if (havegen != "") {
    for (n in gid) {
      if (!(n in tid)) fault(n ": a routine MIG generated, with no line in " def " (unclassified)")
      else if (gid[n] != "-" && gid[n] + 0 != tid[n])
	fault(n ": id " tid[n] " in " def ", " gid[n] " in its stub")
    }
    for (n in tid)
      if (!(n in gid)) fault(n ": a line in " def ", and no routine generated")
  }
  if (bad) exit 1
  printf "rpc-class-check: %d lines", nlines
  if (havegen != "") printf ", %d routines generated", ngen
  if (ndoc) printf ", %d of the document", ndoc
  print ": ok"
}')
st=$?
# The faults in one order, whatever awk's.
[ -z "$out" ] || printf '%s\n' "$out" | sort
exit $st
