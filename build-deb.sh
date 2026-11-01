#!/usr/bin/env bash
# Package prebuilt artifacts; never compile, install, or use containers.
set -euo pipefail
repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
exec python3 "$repo_dir/tools/package_deb.py" "$@"
