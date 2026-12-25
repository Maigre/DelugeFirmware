#!/usr/bin/env bash
# fork/sync-upstream.sh - bring upstream's main (SynthstromAudible/DelugeFirmware) into our `maigre`. Run by hand.
#
#   fork/sync-upstream.sh [-n]
#     -n  report only: what would come in, and which files would conflict; nothing moves
#
# It merges on a branch of its own, sync/<upstream sha>, in its own worktree, runs fork/verify.sh there, and prints the
# two commands that land it. It never pushes, never moves `maigre`, and never rebases. A conflict leaves the
# worktree for a human. The loop never runs it: an upstream merge is Thomas's to start.
set -u
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(git -C "$HERE" rev-parse --show-toplevel)
DRY=0; [ "${1:-}" = -n ] && DRY=1
UPSTREAM=https://github.com/SynthstromAudible/DelugeFirmware.git
G() { git -C "$REPO" "$@"; }

G remote get-url upstream >/dev/null 2>&1 || G remote add upstream "$UPSTREAM"
G fetch -q --no-tags upstream main || { echo "cannot reach upstream"; exit 1; }
UP=$(G rev-parse FETCH_HEAD); S=${UP:0:9}
echo "upstream main: $(G log -1 --format='%h %cs %s' "$UP")"
if G merge-base --is-ancestor "$UP" maigre; then echo "maigre already has it - nothing to do"; exit 0; fi
echo "to merge: $(G rev-list --count maigre.."$UP") commit(s)"
OUT=$(G merge-tree --write-tree --name-only --no-messages maigre "$UP"); RC=$?
[ $RC -le 1 ] || { echo "merge-tree could not run"; exit 1; }
if [ $RC -eq 1 ]; then echo "would conflict in:"; echo "$OUT" | tail -n +2 | sed '/^$/d; s/^/    /'; else echo "merges clean"; fi
[ $DRY = 1 ] && exit $RC

WT=$REPO/build-sync/$S; B=sync/$S
[ -e "$WT" ] && { echo "$WT is there from an earlier run: finish it or remove it (git worktree remove)"; exit 1; }
G worktree add -q -b "$B" "$WT" maigre || exit 1
if ! git -C "$WT" merge -q --no-ff -m "Merge upstream main $S into maigre" "$UP"; then
    echo "CONFLICT: resolve in $WT, commit, run fork/verify.sh there, then land as below"
    RC=1
else
    (cd "$WT" && fork/verify.sh) && RC=0 || { echo "merged, but the check is RED: read $WT/build-verify/*.log"; RC=1; }
fi
echo; echo "To land, once green:"
echo "    git -C $REPO push origin $B:maigre"
echo "    git -C $REPO worktree remove --force $WT"
exit $RC
