#!/usr/bin/env bash
# Run a staged Linux installation against a local libiio 0.26 fixture only.
set -euo pipefail
prefix=$(realpath "$1")
tests=$(dirname "$(realpath "$0")")
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
mkdir "$root/modules"
cp "$prefix"/lib/sdrpp/plugins/{plutosdr_source,radio}.so "$root/modules/"
g++ -std=c++17 -O2 -shared -fPIC "$tests/fixture.cpp" -o "$root/libiio.so.0"
g++ "$tests/close.cpp" -lX11 -o "$root/close"
libs="$root:$prefix/lib"
LD_LIBRARY_PATH="$libs" ldd "$root/modules/plutosdr_source.so" | grep -F "libiio.so.0 => $root/libiio.so.0"
cat > "$root/config.json" <<JSON
{"source":"PlutoSDR","modulesDirectory":"$root/modules","resourcesDirectory":"$prefix/share/sdrpp",
 "moduleInstances":{"PlutoSDR Source":{"module":"plutosdr_source","enabled":true},"Radio":{"module":"radio","enabled":true}},
 "streams":{"Radio":{"sink":"None","volume":1.0,"muted":true}},"modules":[],"decimation":1,
 "fftRate":20,"fftSize":65536,"windowSize":{"w":1024,"h":720}}
JSON
echo '{"Radio":{"selectedDemodId":1,"WFM":{"bandwidth":150000.0}}}' > "$root/radio_config.json"
cat > "$root/plutosdr_source_config.json" <<JSON
{"device":"LibreSDR fixture","devices":{"LibreSDR fixture":{"kernelBuffers":${PLUTO_FIXTURE_BUFFERS:-16},"samplerate":$3,"iqmode":"$2","rfinput":"${5:-rx1}"}}}
JSON
ulimit -c 0
env -u WAYLAND_DISPLAY XDG_SESSION_TYPE=x11 xvfb-run -a bash -ec '
    LD_LIBRARY_PATH="$1" stdbuf -oL "$2/bin/sdrpp" --root "$3" --autostart &
    app=$!
    trap "kill -TERM $app 2>/dev/null || true" EXIT
    sleep "$4"
    "$3/close"
    wait "$app"
    trap - EXIT
' bash "$libs" "$prefix" "$root" "${4:-15}"
