#!/usr/bin/env bash
# Build only project-local dependencies. Existing system Abseil runtime is required.
set -euo pipefail
cd "$(dirname "$0")/.."
project_dir="$PWD"
archive_dir="$project_dir/third_party/downloads"
mkdir -p "$archive_dir" third_party/src third_party/local
if [[ ! -f "$archive_dir/s2geometry_0.10.0.orig.tar.gz" || ! -f "$archive_dir/libabsl-dev_0~20210324.2-2ubuntu0.3_amd64.deb" ]]; then
    cat >&2 <<'EOF'
Place these two archives in third_party/downloads, then rerun:
https://mirrors.tuna.tsinghua.edu.cn/ubuntu/pool/universe/s/s2geometry/s2geometry_0.10.0.orig.tar.gz
Ubuntu 22.04 package: libabsl-dev=0~20210324.2-2ubuntu0.3 (apt-get download, no installation).
The script checks both archive SHA-256 values before unpacking. See README.md for requirements.
EOF
    exit 1
fi
(cd "$archive_dir" && sha256sum --check <<'EOF'
1c17b04f1ea20ed09a67a83151ddd5d8529716f509dde49a8190618d70532a3d  s2geometry_0.10.0.orig.tar.gz
f599b3ae08794ac1a687e772e210b19654a628b3642f819d4462d13bdf4b32c9  libabsl-dev_0~20210324.2-2ubuntu0.3_amd64.deb
EOF
)
if [[ ! -f third_party/src/s2geometry-0.10.0/CMakeLists.txt ]]; then
    tar -xzf "$archive_dir/s2geometry_0.10.0.orig.tar.gz" -C third_party/src
fi
dpkg-deb -x "$archive_dir/libabsl-dev_0~20210324.2-2ubuntu0.3_amd64.deb" third_party/local
python3 - <<'PY'
from pathlib import Path
library_dir = Path('third_party/local/usr/lib/x86_64-linux-gnu')
for runtime in Path('/usr/lib/x86_64-linux-gnu').glob('libabsl*.so.*'):
    link = library_dir / runtime.name
    if not link.exists():
        link.symlink_to(runtime)
header = Path('third_party/src/s2geometry-0.10.0/src/s2/s2closest_cell_query_base.h')
old = 'return absl::HashOf(x.cell_id.id(), x.label);'
new = ('return absl::Hash<decltype(std::make_pair(x.cell_id.id(), x.label))>{}('
       '\n          std::make_pair(x.cell_id.id(), x.label));')
source = header.read_text()
if old in source:
    header.write_text(source.replace(old, new))
elif new not in source:
    raise SystemExit('unexpected S2 source; compatibility patch not applied')
PY
cmake -S third_party/src/s2geometry-0.10.0 -B build/s2 \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_EXAMPLES=OFF \
    -DWITH_PYTHON=OFF -DCMAKE_INSTALL_PREFIX="$project_dir/third_party/s2" \
    -Dabsl_DIR="$project_dir/third_party/local/usr/lib/x86_64-linux-gnu/cmake/absl"
cmake --build build/s2 -j4
