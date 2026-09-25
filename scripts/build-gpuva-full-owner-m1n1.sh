#!/bin/bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "usage: $0 OUTPUT_DIRECTORY" >&2
  exit 2
fi

repo=$(cd "$(dirname "$0")/.." && pwd)
output=$1
mkdir -p "$output"
output=$(cd "$output" && pwd)

export PATH="/opt/homebrew/bin:/Users/pavel/.rustup/toolchains/stable-aarch64-apple-darwin/bin:$PATH"
export TOOLCHAIN=/opt/homebrew/Cellar/llvm/22.1.8/bin/
export LLDDIR=/tmp/agx-lld-dir/

if [ -n "$(/opt/homebrew/bin/git -C "$repo/m1n1_windows" status --porcelain --untracked-files=no)" ]; then
  echo "m1n1 source is dirty" >&2
  exit 1
fi

/Applications/Xcode.app/Contents/Developer/usr/bin/make -C "$repo/m1n1_windows" \
  IOMFB_FULL_OWNER=1 -j4 build/m1n1.macho

cfg="$repo/m1n1_windows/build/build_cfg.h"
if ! grep -qx '#define DCP_IOMFB_FULL_OWNER' "$cfg"; then
  echo "full-owner build flag absent from generated config" >&2
  exit 1
fi

abi_json=$(python3 "$repo/scripts/gpuva-abi-contract.py" source "$repo")
abi_version=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["gpuva_v5_version"])' "$abi_json")
image_name="m1n1-g2-abi${abi_version}-iomfb-owner.macho"
cp "$repo/m1n1_windows/build/m1n1.macho" "$output/$image_name"
python3 - "$repo" "$output" "$image_name" "$abi_json" <<'PY'
import hashlib
import json
import subprocess
import sys
from pathlib import Path

repo = Path(sys.argv[1])
output = Path(sys.argv[2])
image = output / sys.argv[3]
provides_abi = json.loads(sys.argv[4])
config = repo / 'm1n1_windows/build/build_cfg.h'
script = repo / 'scripts/build-gpuva-full-owner-m1n1.sh'

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

head = subprocess.check_output(
    ['/opt/homebrew/bin/git', '-C', str(repo / 'm1n1_windows'),
     'rev-parse', 'HEAD'], text=True).strip()
data = {
    'schema': 2,
    'm1n1_commit': head,
    'profile': 'J313_GPUVA_FULL_OWNER',
    'make_flags': {'IOMFB_FULL_OWNER': 1},
    'compiler': '/opt/homebrew/Cellar/llvm/22.1.8/bin/',
    'linker': '/tmp/agx-lld-dir/',
    'generated_config_sha256': sha(config),
    'build_script_sha256': sha(script),
    'macho_sha256': sha(image),
    'image_name': image.name,
    'provides_abi': provides_abi,
}
(output / 'm1n1-build-info.json').write_text(
    json.dumps(data, sort_keys=True, indent=2) + '\n')
print(json.dumps(data, sort_keys=True))
PY
