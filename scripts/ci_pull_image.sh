#!/usr/bin/env bash
# Pulls the shared CI image, retrying when the registry refuses or drops the pull.
#
#   bash scripts/ci_pull_image.sh <image>
#
# Every job of a run pulls the same multi-gigabyte image within the same minutes, and ghcr.io answers some of them with
# TOOMANYREQUESTS. docker gives up on that after a few quick tries, so the waits here are long enough for the limit to
# clear, and random so that the jobs refused together do not return together. Layers already downloaded are kept between
# attempts. MORPH_CI_PULL_DELAY (seconds) scales the wait.
set -euo pipefail

image="$1"
delay="${MORPH_CI_PULL_DELAY:-30}"
attempts=5

for attempt in $(seq "$attempts"); do
  if docker pull --quiet "$image"; then
    exit 0
  fi
  if [ "$attempt" -lt "$attempts" ]; then
    wait=$((delay * attempt + RANDOM % (delay + 1)))
    echo "::warning title=shared CI image::pull attempt ${attempt} of ${attempts} failed; next in ${wait} s"
    sleep "$wait"
  fi
done

echo "::error title=shared CI image::cannot pull ${image} after ${attempts} attempts; the last error is above. If it is 'denied', the package is private: its 'Manage Actions access' must list this repository, and a pull request from a fork cannot read it."
exit 1
