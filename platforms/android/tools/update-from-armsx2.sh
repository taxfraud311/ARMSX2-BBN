#!/bin/bash
# Brings ARMSX2-BBN up to date with ARMSX2's latest backend, then builds the APK.
#   1. fetches ARMSX2 (remote "upstream", added if missing) and merges its master into this branch;
#   2. stops on a merge conflict, for it to be resolved by hand (the BBN changes touch only
#      platforms/android, mostly app/src/main/{cpp/psbbn,java/com/armsx2/ui/ps2});
#   3. builds the debug APK (applicationId com.armsx2.psbbn, beside an official ARMSX2 install).
# It does not push: check the build, then `git push origin HEAD`.
# Usage: platforms/android/tools/update-from-armsx2.sh [--no-build]
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
if [ -n "$(git status --porcelain)" ]; then echo "uncommitted changes: commit or stash them first" >&2; exit 1; fi
git remote get-url upstream >/dev/null 2>&1 || git remote add upstream https://github.com/ARMSX2/ARMSX2.git
git fetch upstream master
new=$(git rev-list --count HEAD..upstream/master)
if [ "$new" = 0 ]; then echo "already up to date with ARMSX2 ($(git rev-parse --short upstream/master))"
else
    echo "merging $new new ARMSX2 commit(s) up to $(git rev-parse --short upstream/master)"
    if ! git merge --no-edit -m "Merge ARMSX2 $(git rev-parse --short upstream/master) into ARMSX2-BBN" upstream/master; then
        echo; echo "merge conflict: resolve, then 'git commit' and run this again" >&2
        git diff --name-only --diff-filter=U >&2
        exit 1
    fi
fi
[ "${1:-}" = --no-build ] && exit 0
cd platforms/android
./gradlew --no-daemon -q :app:assembleGithubDebug -Parmsx2.applicationId=com.armsx2.psbbn "${@:2}"
ls -l app/build/outputs/apk/github/debug/*.apk
