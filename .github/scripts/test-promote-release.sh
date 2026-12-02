#!/usr/bin/env bash
# Exercise the same Git operations as the tag workflow without a GitHub account.
set -euo pipefail
script=$(cd "$(dirname "$0")" && pwd)/promote-release.sh
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
target="$scratch/official.git"
git init -q --bare --initial-branch=main "$target"
git init -q --initial-branch=dev "$scratch/dev"
cd "$scratch/dev"
git config user.name 'Fixture'
git config user.email 'fixture@example.invalid'
git commit -qm 'Initial development' --allow-empty
echo 'First' > firmware.txt
git add firmware.txt
git commit -qm 'First development release candidate'
first=$(git rev-parse HEAD)
git tag -a v1.0.0 -m 'First official firmware'
echo 'Untracked local config' > local.env
official() { git --git-dir="$target" "$@"; }
# Simulate an outage after main is visible but before GitHub accepts the tag.
cat > "$target/hooks/update" <<'HOOK'
#!/usr/bin/env bash
[[ $1 != refs/tags/* || ! -f hold-tags ]]
HOOK
chmod +x "$target/hooks/update"
touch "$target/hold-tags"
if bash "$script" "$target" v1.0.0 "$first"; then exit 1; fi
staged=$(official rev-parse main)
if official show-ref --verify --quiet refs/tags/v1.0.0; then exit 1; fi
rm "$target/hold-tags"
bash "$script" "$target" v1.0.0 "$first"
bash "$script" "$target" v1.0.0 "$first"
[[ $(official rev-parse main) == "$staged" ]]
[[ $(official rev-list --all --count) == 1 ]]
[[ $(official rev-parse main) == "$(official rev-parse v1.0.0)" ]]
[[ $(official rev-parse 'main^{tree}') == "$(git rev-parse "$first^{tree}")" ]]
official show -s --format=%B main | grep -Fx 'First official firmware'
if official cat-file -e "$first^{commit}" 2>/dev/null; then exit 1; fi

echo 'Second' >> firmware.txt
git commit -qam 'Another candidate'
second=$(git rev-parse HEAD)
git tag v1.1.0
bash "$script" "$target" v1.1.0 "$second"
[[ $(official rev-list --all --count) == 2 ]]
[[ $(official rev-parse main^) == "$(official rev-parse v1.0.0)" ]]
[[ $(official rev-parse 'main^{tree}') == "$(git rev-parse "$second^{tree}")" ]]
official update-ref -d refs/tags/v1.0.0
bash "$script" "$target" v1.0.0 "$first"
[[ $(official rev-parse v1.0.0) == "$staged" && $(official rev-list --all --count) == 2 ]]
if bash "$script" "$target" v1.0.0 "$second"; then exit 1; fi
if bash "$script" "$target" v1.1.1-rc1 "$second"; then exit 1; fi
[[ $(official rev-parse main) == "$(official rev-parse v1.1.0)" ]]
[[ $(official for-each-ref --format='%(refname)' | wc -l) -eq 3 ]]
echo 'Verified independent release history, annotations, retries and tag conflicts'
