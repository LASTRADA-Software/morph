#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Prints how the compile cache served this job, from inside the `ci-image`
# container that .github/actions/pace-image starts: pace-cc's hit and miss
# counts, then pace-kv's eviction counters.
#
# The hit count alone cannot tell a seed that was stale from one that is too
# small. Evictions during the build mean the store's --storage-max-disk no
# longer holds one build's objects, so the next build misses whatever this one
# pushed out. pace-kv serves the counters on its metrics port only inside the
# container's network namespace, so the request is made from in there.
#
# Never fails the job: a report that cannot be read says so and exits 0.
set -uo pipefail

container="${1:-ci-image}"

stats="$(docker exec "$container" pace-cc --show-stats)" || echo "pace-cc --show-stats failed"
printf '%s\n' "$stats"

echo
echo "pace-kv eviction counters:"
# bash's /dev/tcp, because the image is not known to carry curl.
metrics="$(docker exec "$container" bash -c '
    exec 3<>/dev/tcp/127.0.0.1/9259 || exit 1
    printf "GET /metrics HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n" >&3
    cat <&3' 2>/dev/null)"
if [ -z "$metrics" ]; then
    echo "  unavailable: nothing answered on 127.0.0.1:9259 (pace-kv started without --metrics?)"
    exit 0
fi
counters="$(printf '%s\n' "$metrics" | grep -E '^pace_(evictions|evicted_unfetched)_total')"
if [ -z "$counters" ]; then
    echo "  unavailable: /metrics answered without pace_evictions_total"
    exit 0
fi
printf '%s\n' "$counters" | sed 's/^/  /'

# An object evicted before anything read it was stored in vain. When a build loses more of them than it compiled files,
# the store keeps almost nothing for the next run, which reads as an ordinary low hit rate otherwise.
unfetched="$(awk '$1 == "pace_evicted_unfetched_total" { printf "%d", $2; exit }' <<< "$counters")"
misses="$(awk '$1 == "misses" { print $3; exit }' <<< "$stats")"
if [ "${misses:-0}" -gt 0 ] && [ "${unfetched:-0}" -gt "$misses" ]; then
    echo "::warning title=compile-cache seed::the store dropped ${unfetched} new entries unread while ${misses} files compiled, so the next run finds little in it; raise this job's max-disk or start its seed under a new name"
fi
exit 0
