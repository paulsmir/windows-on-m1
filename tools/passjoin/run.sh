#!/bin/bash
# PASS-JOIN pixel probe: the probe with the switches on, then off, then the verdict.
#   RUNNER=<run-tool-long.sh> PROBE=<agx_d3d12_probe.exe> EVID=<evidence dir> tools/passjoin/run.sh
# RUNNER is the bench's own tool runner: <tag> <local exe> <guest name> "<args>" <env names> <env values>.
set -u
: "${RUNNER:?}" "${PROBE:?}" "${EVID:?}"
export EVID
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$EVID"
for arm in on off; do
  tag=pj-$arm
  if ls "$EVID/tool-$tag-"* >/dev/null 2>&1; then echo "PASSJOIN_STOP old evidence of $tag in $EVID"; exit 1; fi
  names=APPLE_AGX_D3D12_JOB_BARRIERS; values=1
  [ $arm = off ] && { names=$names,APPLE_AGX_PASS_JOIN,APPLE_AGX_STENCIL_CLEAR_JOIN; values=$values,0,0; }
  bash "$RUNNER" "$tag" "$PROBE" "$(basename "$PROBE")" "only PASSJOIN" "$names" "$values" || { echo "PASSJOIN_STOP run $tag"; exit 1; }
done
python3 "$here/verdict.py" "$EVID"
