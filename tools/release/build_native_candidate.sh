#!/usr/bin/env bash
# Produce the paired S3 image and corresponding source from one committed build.
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd -P)"
image=$(cat "$root/tools/idf6/container-image.txt")
fail() { echo "native firmware: $*" >&2; exit 1; }

# Both the container and an explicitly selected local IDF environment run this
# sequence while the compiler, exact source trees and original link inputs exist.
if [[ ${1:-} == _build ]]; then
  [[ $# == 6 ]] || fail 'invalid internal build arguments'
  source_sha=$2
  work=$3
  cache=$4
  export_dir=$5
  download=$6
  cd "$root"
  [[ "$(git rev-parse HEAD)" == "$source_sha" ]] || fail 'source checkout changed'
  set -- --work "$work" --cache "$cache"
  if [[ "$download" == online ]]; then set -- "$@" --online; fi
  python tools/idf6/build.py "$@"
  python tools/idf6/audit_firmware.py "$work/build" --release > "$work/build/firmware_audit.json"
  python tools/idf6/capture_relink.py --build "$work/build" --work "$work" \
    --source-sha "$source_sha" --output "$work/build/firmware_relink.json"
  bundle=$(python tools/release/firmware_compliance.py prepare --root "$root" \
    --build-dir "$work/build" --native-work "$work" --source-sha "$source_sha" --output "$work/compliance")
  name=${bundle##*/}
  [[ "$name" =~ ^firmware_compliance_[0-9a-f]{64}\.tar\.gz$ &&
     "$bundle" == "$work/compliance/$name" && -f "$bundle" && ! -L "$bundle" ]] || fail 'invalid bundle output'
  cp "$work/build/litch_esp32s3.bin" "$export_dir/firmware.bin"
  cp "$bundle" "$export_dir/$name"
  exit 0
fi

source_sha=''
output=''
while [[ $# -gt 0 ]]; do
  case "$1" in
    --source-sha) source_sha=${2:?missing source commit}; shift 2 ;;
    --output) output=${2:?missing output directory}; shift 2 ;;
    *) fail 'usage: build_native_candidate.sh --source-sha <commit> --output <new-directory>' ;;
  esac
done
[[ "$source_sha" =~ ^[0-9a-f]{40}$ && -n "$output" ]] || fail 'a full source SHA and a new output directory are required'
cd "$root"
[[ "$(git rev-parse HEAD)" == "$source_sha" ]] || fail 'checkout does not match the selected firmware commit'
[[ -z "$(git status --porcelain --untracked-files=normal)" ]] || fail 'commit local changes before building the release source'
engine_sha=$(git rev-parse "$source_sha:lib/litch-max")
[[ "$(git -C lib/litch-max rev-parse HEAD)" == "$engine_sha" ]] || fail 'initialize the Litch-Max submodule at the selected gitlink'
parent=$(cd "$(dirname "$output")" && pwd -P)
output="$parent/$(basename "$output")"
[[ ! -e "$output" && ! -L "$output" ]] || fail 'output already exists'
scratch=$(mktemp -d)
scratch=$(cd "$scratch" && pwd -P)
stage=''
cleanup() {
  rm -rf -- "$scratch"
  if [[ -n "$stage" ]]; then rm -rf -- "$stage"; fi
}
trap cleanup EXIT
stage=$(mktemp -d "$parent/.litch-native-XXXXXX")

# Linked worktrees can point to Git metadata outside their worktree. Export
# only the two reviewed commits into ordinary Git checkouts at a stable mount.
checkout_commit() {
  git init -q "$2"
  git -C "$2" fetch -q --depth=1 --no-tags "$1" HEAD
  git -C "$2" checkout -q --detach FETCH_HEAD
  [[ "$(git -C "$2" rev-parse HEAD)" == "$3" ]] || fail 'source changed during checkout'
}
checkout_commit "$root" "$scratch/project" "$source_sha"
checkout_commit "$root/lib/litch-max" "$scratch/project/lib/litch-max" "$engine_sha"

case "${LITCH_RELEASE_BUILD_ENV:-docker}" in
  docker)
    docker run --rm --platform linux/amd64 \
      --mount "type=bind,source=$scratch/project,target=/project,readonly" \
      --mount "type=bind,source=$stage,target=/output" --workdir /project \
      --env GIT_CONFIG_COUNT=2 --env GIT_CONFIG_KEY_0=safe.directory --env GIT_CONFIG_VALUE_0=/project \
      --env GIT_CONFIG_KEY_1=safe.directory --env GIT_CONFIG_VALUE_1=/project/lib/litch-max \
      --env PYTHONDONTWRITEBYTECODE=1 --env "LITCH_RELEASE_DOCKER_IMAGE=$image" \
      "$image" bash tools/release/build_native_candidate.sh _build \
      "$source_sha" /tmp/litch-build /tmp/litch-downloads /output online
    ;;
  activated)
    cache=${LITCH_RELEASE_CACHE:-$scratch/downloads}
    download=online
    if [[ -n "${LITCH_RELEASE_CACHE:-}" ]]; then
      cache=$(cd "$cache" && pwd -P)
      download=offline
    fi
    LITCH_RELEASE_DOCKER_IMAGE= PYTHONDONTWRITEBYTECODE=1 bash "$scratch/project/tools/release/build_native_candidate.sh" _build \
      "$source_sha" "$scratch/work" "$cache" "$stage" "$download"
    ;;
  *) fail 'LITCH_RELEASE_BUILD_ENV must be docker or activated' ;;
esac
# Move the verified image and source bundle into the output directory together.
python3 -c 'import os,sys; os.rename(sys.argv[1],sys.argv[2])' "$stage" "$output"
stage=''
