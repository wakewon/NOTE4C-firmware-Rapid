#!/usr/bin/env bash
# Copy one source tree into the release repository, with only release parents.
set -euo pipefail

target=${1:?release repository}
tag=${2:?release tag}
source_commit=$(git rev-parse --verify "${3:?source revision}^{commit}")
release_repo=${4:-}
tree=$(git rev-parse "$source_commit^{tree}")
version_part='(0|[1-9][0-9]*)'
if ! [[ $tag =~ ^v$version_part\.$version_part\.$version_part$ ]]; then
    echo "Invalid stable release tag: $tag" >&2
    exit 1
fi

main=refs/heads/main
tag_ref=refs/tags/$tag
notes=$(git for-each-ref --format='%(if:equals=tag)%(objecttype)%(then)%(contents:subject)%0a%0a%(contents:body)%(end)' "$tag_ref")
for attempt in 1 2 3; do
    refs=$(git ls-remote --refs "$target" "$main" "$tag_ref")
    tip=$(awk -v ref="$main" '$2 == ref { print $1 }' <<< "$refs")
    existing=$(awk -v ref="$tag_ref" '$2 == ref { print $1 }' <<< "$refs")
    set --
    snapshot=
    if [[ -n $tip ]]; then
        git fetch --quiet --no-tags "$target" "$main"
        tip=$(git rev-parse 'FETCH_HEAD^{commit}')
        set -- -p "$tip"
    fi
    if [[ -n $existing ]]; then
        git fetch --quiet --no-tags "$target" "$tag_ref"
        published=$(git rev-parse 'FETCH_HEAD^{commit}')
        origin=$(git show -s --format='%(trailers:key=Source-Commit,valueonly)' "$published")
        if [[ -n $tip && $origin == "$source_commit" && $(git rev-parse "$published^{tree}") == "$tree" ]] &&
            git merge-base --is-ancestor "$published" "$tip"; then
            echo "$tag already points to the verified release snapshot $published"
            exit 0
        fi
        echo "The published $tag differs from this source. Its tag has been preserved." >&2
        exit 1
    fi
    if [[ -n $tip ]]; then
        # Another release can advance main while this one is waiting for its tag.
        snapshot=$(git log -1 --format=%H --grep="^Source-Commit: $source_commit$" "$tip")
        if [[ -n $snapshot && ( $(git rev-parse "$snapshot^{tree}") != "$tree" || $(git show -s --format=%s "$snapshot") != "InkAgenda $tag" ) ]]; then
            echo "The staged snapshot for $source_commit differs from $tag." >&2
            exit 1
        fi
    fi
    if [[ -z $snapshot ]]; then
        # commit-tree never consults the working tree, index, or development parents.
        snapshot=$(git -c user.name='InkAgenda Release' -c user.email='41898282+github-actions[bot]@users.noreply.github.com' \
            commit-tree "$tree" "$@" -m "InkAgenda $tag" -m "$notes" -m "Source-Commit: $source_commit")
        if ! git push "$target" "$snapshot:$main"; then
            continue # Refetch after a concurrent release advances main.
        fi
    fi
    if [[ -n $release_repo ]]; then
        # On an empty repository GitHub needs to register the workflow on main
        # before it can dispatch a tag push to that workflow.
        state=
        for _ in {1..12}; do
            state=$(gh api "repos/$release_repo/actions/workflows/firmware-release.yml" --jq .state) || state=
            [[ $state == active ]] && break
            sleep 5
        done
        if [[ $state != active ]]; then
            echo "The official workflow is not active yet. Retry to push $tag." >&2
            exit 1
        fi
    fi
    if git push "$target" "$snapshot:$tag_ref"; then
        exit 0
    fi
    echo "Tag push failed on attempt $attempt" >&2
done
exit 1
