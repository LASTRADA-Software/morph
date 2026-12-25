#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Deletes the compile-cache seeds pull requests no longer need, from the packages that hold nothing else.
#
#   bash scripts/ci_pr_seed_sweep.sh [--dry-run]
#
# ci.yml's build jobs save a seed per pull request as morph-pr-seed-<os>:pr-<number>-<job>. A version goes when every
# pull request its tags name is closed, or when it has no tag, which is what a newer push leaves of the seed it
# replaced. An untagged version younger than an hour stays, because a job may still be downloading it. Master's seeds
# are in other packages and are never listed here.
#
# Needs GITHUB_REPOSITORY and a gh token with `packages: write` and `pull-requests: read`. A deletion the registry
# refuses is a warning, and the next sweep tries again: it refuses the last version of a package, for one.
set -euo pipefail

dry_run=false
if [ "${1:-}" = --dry-run ]; then dry_run=true; fi

owner="${GITHUB_REPOSITORY%%/*}"
cutoff="$(date -u -d '1 hour ago' +%Y-%m-%dT%H:%M:%SZ)"

# Every open pull request's number, once. A sweep that cannot list them stops here and deletes nothing.
open=" $(gh api --paginate "repos/${GITHUB_REPOSITORY}/pulls?state=open&per_page=100" --jq '.[].number' | tr '\n' ' ') "

for package in morph-pr-seed-linux morph-pr-seed-windows; do
  api="orgs/${owner}/packages/container/${package}/versions"
  # One line per version: its id, when it last changed, and its tags. The package does not exist until a pull request
  # has saved its first seed.
  if ! versions="$(gh api --paginate "${api}?per_page=100" \
      --jq '.[] | "\(.id) \(.updated_at) \(.metadata.container.tags | join(" "))"')"; then
    echo "::warning title=pull request seeds::cannot list ${package}; nothing deleted from it"
    continue
  fi
  while read -r id updated tags; do
    [ -n "$id" ] || continue
    keep=false
    if [ -z "$tags" ] && [[ "$updated" > "$cutoff" ]]; then keep=true; fi
    for tag in $tags; do
      # A tag of any other form is not one ci.yml writes, so it is not this script's to delete.
      if [[ ! "$tag" =~ ^pr-([0-9]+)- ]] || [[ "$open" == *" ${BASH_REMATCH[1]} "* ]]; then keep=true; fi
    done
    if $keep; then continue; fi
    echo "delete ${package} ${id} (${tags:-untagged}, ${updated})"
    if ! $dry_run && ! gh api -X DELETE "${api}/${id}"; then
      echo "::warning title=pull request seeds::could not delete ${package} version ${id}"
    fi
  done <<< "$versions"
done
