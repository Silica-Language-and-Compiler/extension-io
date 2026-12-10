#!/usr/bin/env bash
# Tests what an extension-io program does with its streams: standard input, pipes, prompts.
#
#   tools/test-streams.sh [<io.zip>]     # default: packages one into dist/ first
#
# It installs the zip into copies of the programs in examples/, builds them, and runs them.
set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
zip="${1:-$("$root/tools/package.sh")}"
case "$zip" in /*) ;; *) zip="$PWD/$zip" ;; esac
work="$(mktemp -d "${TMPDIR:-/tmp}/silica-io.XXXXXX")" || exit 1
trap 'rm -rf "$work"' EXIT
cd "$work" || exit 1

for example in cat keep_stdin; do
  cp -R "$root/examples/$example" .
  rm -rf "$example/ext" "$example/.silica-build"
  (cd "$example" && silica install "$zip" && silica build .) > build.log 2>&1 || { cat build.log; exit 1; }
done
cat="$work/cat/.silica-build/cat/cat"
keep="$work/keep_stdin/.silica-build/keep_stdin/keep_stdin"
failed=0

same() { # same <label> <expected> <actual>
  if [ "$2" == "$3" ]; then
    echo "ok    $1"
  else
    echo "FAIL  $1"; echo "--- expected"; printf '%s\n' "$2"; echo "--- got"; printf '%s\n' "$3"
    failed=1
  fi
}
sum() { cksum < "$1"; }

printf 'one\ntwo\n' > a
head -c 3000000 /dev/urandom > big
: > empty
printf 'x\000y\nexit\nz\n' > odd

same "a file"               "$(printf 'one\ntwo\n2')"          "$("$cat" a; echo $?)"
for mode in "" --copy; do
  # shellcheck disable=SC2086
  {
    "$cat" $mode big odd empty < /dev/null > out;        cat big odd > want
    same "files${mode:+, }$mode"          "$(sum want)" "$(sum out)"
    "$cat" $mode < big > out
    same "standard input${mode:+, }$mode" "$(sum big)" "$(sum out)"
    cat big | "$cat" $mode - > out
    same "a pipe${mode:+, }$mode"         "$(sum big)" "$(sum out)"
    "$cat" $mode /dev/stdin < odd > out
    same "/dev/stdin${mode:+, }$mode"     "$(sum odd)" "$(sum out)"
    "$cat" $mode /dev/fd/0 < odd > out
    same "/dev/fd/0${mode:+, }$mode"      "$(sum odd)" "$(sum out)"
  }
done
same "no such file"         "ENOENT: No such file or directory 1" "$("$cat" nope 2>&1) $("$cat" nope 2>/dev/null; echo $?)"
same "a folder"             "EISDIR: Is a directory"       "$("$cat" . 2>&1)"
same "closed standard input" "EBADF: Bad file descriptor"  "$("$cat" - <&- 2>&1)"
same "closed input, a file"  "$(cat a)"                    "$("$cat" a <&-)"
same "closed output"        "EBADF: Bad file descriptor"   "$( { "$cat" a >&-; } 2>&1)"

# A reader that leaves ends the program, by SIGPIPE. A CI runner may start its jobs with SIGPIPE
# ignored, which programs inherit and bash cannot undo, so perl puts it back.
perl -e '$SIG{PIPE} = "DEFAULT"; exec @ARGV' "$cat" big 2>/dev/null | head -c 1 > /dev/null
same "SIGPIPE"              141                            "${PIPESTATUS[0]}"

# Short reads come at once: the first line is out long before the pipe ends.
(echo first; sleep 3) | "$cat" > early &
sleep 1.5
same "short reads"          first                          "$(cat early)"
wait

# Prompts take their line and nothing after it.
printf 'yes\n\nlast' > answers
same "ask"                  "$(printf 'answer: yes\nanswer: \nanswer: last\n(end of input)')" "$("$cat" --ask 1? 2? 3? 4? < answers 2>/dev/null)"
same "ask, on stderr"       "1? "                          "$("$cat" --ask '1?' < answers 2>&1 >/dev/null)"
same "ask leaves the rest"  "$(printf 'answer: l1\nl2\nl3')" "$( (echo l1; echo l2; echo l3) | ("$cat" --ask 1? 2>/dev/null; cat))"
same "ask, closed input"    "EBADF: Bad file descriptor"   "$("$cat" --ask 1? <&- 2>&1 >/dev/null | sed 's/^1? //')"

# wait_for_exit leaves standard input alone, in a program with no worker at all too.
printf 'p\nexit\nq\n' > list
seen=""; while read -r x; do "$keep"; seen="$seen$x$?,"; done < list
same "a loop keeps its list"  "p2,exit2,q2,"               "$seen"
seen=""; while read -r x; do "$cat" a > /dev/null; seen="$seen$x$?,"; done < list
same "with the worker"        "p2,exit2,q2,"               "$seen"

# Waiting for input costs no processor time.
used="$( { TIMEFORMAT='%U %S'; time (sleep 3 | "$cat"); } 2>&1 | awk '{ print ($1 + $2 < 0.5) ? "idle" : "busy " $0 }')"
same "idle while waiting"     idle                         "$used"

exit "$failed"
