#!/usr/bin/env bash
# Build and test Wolf in a Fedora container, printing only what matters.
#   wolf-dev.sh image             build the dependency image (once, or after its Dockerfile changes)
#   wolf-dev.sh build [target]    incremental build, default target: wolf
#   wolf-dev.sh test [selector]   build wolftests, run everything or a Catch2 selector
set -euo pipefail

# Runs inside the container: /tmp/new holds the source snapshot, /src and /build are volumes.
if [[ "${1:-}" == __inner ]]; then
  mode=$2
  shift 2
  # Copy only files whose content changed, so ninja stays incremental.
  cd /tmp/new
  find . -type f | while IFS= read -r f; do
    cmp -s "$f" "/src/$f" || { mkdir -p "/src/$(dirname "$f")" && cp "$f" "/src/$f"; }
  done
  (cd /src && find . -type f | while IFS= read -r f; do [[ -e "/tmp/new/$f" ]] || rm -f "$f"; done)

  # Hardware tests are off: WSL has no uhid, and the container gets no devices or Docker socket.
  [[ -f /build/build.ninja ]] || cmake -S /src -B /build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_EXTENSIONS=OFF \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=ON \
    -DTEST_VIRTUAL_INPUT=OFF -DTEST_DOCKER=OFF -DTEST_NVIDIA=OFF -DTEST_UHID=OFF

  if [[ $mode == build ]]; then
    ninja -C /build "${1:-wolf}"
    exit
  fi
  ninja -C /build wolftests
  echo @@report
  cd /build/tests
  status=0
  GST_PLUGIN_PATH=/usr/local/lib64/gstreamer-1.0:/usr/local/lib/x86_64-linux-gnu/gstreamer-1.0 \
    XDG_RUNTIME_DIR=/tmp HOST_APPS_STATE_FOLDER=/tmp RUST_LOG=FATAL \
    ./wolftests -o /tmp/report.txt "$@" || status=$?
  printf '\n@@catch\n'
  cat /tmp/report.txt || true
  exit "$status"
fi

image=wolf-dev:fedora
mode=${1:-}
[[ $# -gt 0 ]] && shift
cd "$(git rev-parse --show-toplevel)"
mkdir -p .tmp-local
log=.tmp-local/wolf-dev.log

# On Windows, Docker lives inside WSL.
if command -v docker >/dev/null 2>&1; then
  dk() { docker "$@"; }
else
  dk() { MSYS_NO_PATHCONV=1 wsl.exe -d "${WOLF_WSL_DISTRO:-Ubuntu}" --exec docker "$@"; }
fi

case $mode in
image)
  old=$(dk image inspect -f '{{.Id}}' "$image" 2>/dev/null || true)
  # The official builder stage, minus the part that compiles Wolf itself.
  if tr -d '\r' <docker/wolf.Dockerfile | sed '/^COPY \. \/wolf\//,$d' | dk build -t "$image" - >"$log" 2>&1; then
    # A CMake cache from another toolchain is not reusable; ccache survives.
    new=$(dk image inspect -f '{{.Id}}' "$image")
    [[ -z $old || $old == "$new" ]] || dk volume rm wolf-cli-build >/dev/null 2>&1 || true
    echo "ok: image $image"
  else
    status=$?
    echo "FAIL image (exit $status), full log: $log"
    tail -n 20 "$log"
    exit "$status"
  fi
  ;;
build | test)
  dk image inspect "$image" >/dev/null 2>&1 || {
    echo "cannot find image $image (is Docker running?): bash .claude/scripts/wolf-dev.sh image"
    exit 2
  }
  # Snapshot tracked and new files through a throwaway index: LF endings, real index untouched.
  index=$(git rev-parse --absolute-git-dir)/wolf-dev.index
  cp "$(git rev-parse --git-path index)" "$index"
  GIT_INDEX_FILE=$index git -c core.safecrlf=false add -A
  tree=$(GIT_INDEX_FILE=$index git write-tree)
  rm -f "$index"

  status=0
  git -c core.autocrlf=false -c core.eol=lf archive "$tree" |
    dk run -i --rm -e CCACHE_DIR=/cache/ccache \
      -v wolf-cli-src:/src -v wolf-cli-build:/build -v wolf-cli-ccache:/cache/ccache \
      --entrypoint bash "$image" \
      -c 'mkdir -p /tmp/new && tar x -C /tmp/new && exec bash /tmp/new/.claude/scripts/wolf-dev.sh __inner "$@"' \
      bash "$mode" "$@" >"$log" 2>&1 || status=$?

  if ((status == 0)); then
    if [[ $mode == test ]]; then
      echo "ok: $(grep -a -E '^(All tests passed|test cases:)' "$log" | tail -n 1)"
    elif grep -q '^ninja: no work to do' "$log"; then
      echo "ok: build ${1:-wolf} (no changes)"
    else
      echo "ok: build ${1:-wolf}"
    fi
    exit 0
  fi

  echo "FAIL $mode (exit $status), full log: $log"
  # Container paths become repo-relative.
  relative() { sed -E 's#(^|[ :(])/src/#\1#g' | cut -c1-300; }
  if grep -q '^@@report' "$log"; then
    # The tests ran: show Catch2's report, or the log tail after a crash.
    if grep -q '^test cases:' "$log"; then
      sed -n '/^@@catch/,$p' "$log" | sed -n '/^---/,/^===/p' | head -n 50 | relative || true
      grep -a -E '^(test cases|assertions):' "$log" || true
    else
      tail -n 30 "$log" | relative
    fi
  elif grep -q 'CMake Error' "$log"; then
    grep -a -m 3 -A 6 'CMake Error' "$log" | relative || true
  else
    grep -a -m 15 -E 'error:|Error:|undefined reference' "$log" | relative || tail -n 30 "$log" | relative
  fi
  exit "$status"
  ;;
*)
  sed -n '2,5p' "$(dirname "${BASH_SOURCE[0]}")/wolf-dev.sh" 2>/dev/null || true
  exit 64
  ;;
esac
