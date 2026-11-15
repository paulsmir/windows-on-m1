#!/bin/bash
# Phone, app and store state. Same options as `bench-cam status`.
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
exec python3 "$here/bench_cam.py" status "$@"
