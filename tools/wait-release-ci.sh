#!/usr/bin/env bash
set -euo pipefail

commit=$(git rev-parse HEAD)
echo "Waiting for main CI on $commit"
while true; do
    run=$(gh run list --workflow ci.yaml --branch main --event push --commit "$commit" \
        --limit 1 --json databaseId,status,conclusion \
        --jq '.[0] | select(. != null) | [.databaseId, .status, .conclusion] | @tsv')
    IFS=$'\t' read -r run_id status conclusion <<< "$run"
    if [[ "$status" == completed ]]; then
        url="${GITHUB_SERVER_URL}/${GH_REPO}/actions/runs/${run_id}"
        if [[ "$conclusion" != success ]]; then
            echo "::error::Main CI concluded with ${conclusion} for ${commit}. See ${url}"
            exit 1
        fi
        echo "Using artifacts from $url"
        echo "run-id=$run_id" >> "$GITHUB_OUTPUT"
        break
    fi
    sleep 20
done
