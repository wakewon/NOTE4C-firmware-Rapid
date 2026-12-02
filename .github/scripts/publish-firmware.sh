#!/usr/bin/env bash
set -euo pipefail

repo=${GITHUB_REPOSITORY:?}
tag=${TAG:?}
prefix=InkAgenda-$tag-NOTE4C
files=("$prefix-app.bin" "$prefix-full.bin" SHA256SUMS.txt)
scratch=$(mktemp -d)
cd firmware-artifacts
# Check exactly the two expected names, including the order in the manifest.
sha256sum "${files[0]}" "${files[1]}" | cmp - SHA256SUMS.txt

if draft=$(gh release view "$tag" --repo "$repo" --json isDraft --jq .isDraft); then
    if [[ $draft == false ]]; then
        # A new build can have a different timestamp. Verify the already published
        # pair against its own manifest and leave the public downloads intact.
        gh release download "$tag" --repo "$repo" --dir "$scratch" \
            --pattern "${files[0]}" --pattern "${files[1]}" --pattern SHA256SUMS.txt
        (cd "$scratch" && sha256sum "${files[0]}" "${files[1]}" | cmp - SHA256SUMS.txt)
        echo "Verified existing release $tag"
        exit 0
    fi
else
    source_commit=$(git show -s --format='%(trailers:key=Source-Commit,valueonly)' HEAD)
    # The backticks below format literal filenames and commands in Markdown.
    # shellcheck disable=SC2016
    {
        # The development tag annotation is included in the official commit body.
        git show -s --format=%b HEAD | sed '/^Source-Commit: [[:xdigit:]]\{40\}$/d'
        printf '\n**NOTE4C 固件下载**\n\n'
        printf -- '- `%s-app.bin`，现有设备升级，应用分区偏移 `0x20000`。\n' "$prefix"
        printf -- '- `%s-full.bin`，首次刷写或恢复整机，偏移 `0x0`。整包会覆盖镜像范围内的数据分区，刷写前请备份。\n' "$prefix"
        printf -- '- `SHA256SUMS.txt`，下载到同一目录后运行 `shasum -a 256 -c SHA256SUMS.txt` 校验。\n\n'
        printf '[本版刷写说明](https://github.com/%s/blob/%s/README.md#固件下载) · ' "$repo" "$tag"
        printf '[对应的开发提交](https://github.com/wakewon/NOTE4C-firmware-Rapid/commit/%s)\n' "$source_commit"
    } > "$scratch/notes.md"
    gh release create "$tag" --repo "$repo" --verify-tag --draft --title "墨序 InkAgenda $tag" --notes-file "$scratch/notes.md"
fi

# Failed uploads leave a draft that can be resumed. Public assets are never replaced.
gh release upload "$tag" --repo "$repo" --clobber "${files[@]}"
gh release edit "$tag" --repo "$repo" --draft=false
