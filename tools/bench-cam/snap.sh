#!/bin/bash
# Takes a photo of the bench now. Same options as `bench-cam snap`.
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
exec python3 "$here/bench_cam.py" snap "$@"
