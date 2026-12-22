#!/usr/bin/env bash
# Builds Dekubi for Linux x86_64 inside WSL (Ubuntu 24.04) and puts the AppImage and tar.gz in
# releases/ of the Windows checkout. Same dependencies and Qt as .github/workflows/dekubi-linux.yml.
#
#   wsl -d Ubuntu-24.04 -u root -- bash scripts/build_linux_wsl.sh deps   (once: system packages)
#   wsl -d Ubuntu-24.04 -- bash scripts/build_linux_wsl.sh build          (as the normal user)
#
# The packages hold the program, nx2_switches.txt and Fritchii's recipes (dist/recipes, by
# Frizti's permission): no shaders or user data.
set -euo pipefail

SRC_WIN="/mnt/c/Users/User/projects/Fritchii"
WORK="$HOME/dekubi-linux"
QT_DIR="$HOME/Qt"
QT_VERSION="6.8.3"

deps() {
    apt-get update
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        autoconf cmake clang-20 g++ gcc git glslang-tools libglu1-mesa-dev \
        libpulse-dev libtool libudev-dev libxkbcommon-x11-0 \
        mesa-common-dev nasm ninja-build qt6-base-private-dev \
        qt6-charts-dev qt6-tools-dev libavfilter-dev libavcodec-dev \
        libswscale-dev pkg-config zlib1g-dev libva-dev libvdpau-dev \
        spirv-tools spirv-headers libusb-1.0-0-dev \
        libboost-dev libboost-fiber-dev libboost-context-dev \
        libopus-dev libasound2-dev ccache imagemagick curl file \
        python3-pip python3-venv make perl libssl-dev \
        libxcb-cursor0 libxcb-icccm4 libxcb-image0 libgl1 libegl1 libfontconfig1 libdbus-1-3 \
        libxcb-keysyms1 libxcb-randr0 libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1
}

build() {
    # A private Python environment for the tools Ubuntu 24.04's packages are too old for: CMake
    # (the project needs 3.31; Ubuntu has 3.28) and the Qt installer the CI uses (aqtinstall).
    [ -x "$HOME/.aqt-venv/bin/pip" ] || python3 -m venv "$HOME/.aqt-venv"
    "$HOME/.aqt-venv/bin/pip" install -q --upgrade "cmake>=3.31" aqtinstall
    export PATH="$HOME/.aqt-venv/bin:$PATH"
    cmake --version | head -1
    # Qt the same way the CI installs it, once.
    if [ ! -x "$QT_DIR/$QT_VERSION/gcc_64/bin/qmake" ]; then
        aqt install-qt linux desktop "$QT_VERSION" linux_gcc_64 -m qtcharts -O "$QT_DIR"
    fi
    export QT_ROOT_DIR="$QT_DIR/$QT_VERSION/gcc_64"

    # The committed tree, on Linux's own disk (building through /mnt/c is many times slower).
    if [ ! -d "$WORK/.git" ]; then
        git clone -q --no-hardlinks "$SRC_WIN" "$WORK"
    fi
    git -C "$WORK" fetch -q "$SRC_WIN" HEAD
    git -C "$WORK" checkout -q -f FETCH_HEAD
    cd "$WORK"

    export CCACHE_DIR="$HOME/.ccache"
    # Clang like Fritchii's Linux build (GCC 13 broke JIT chaining), tuned for the target handhelds.
    # A cache made by another compiler (an old clang-18 test) would win over CC/CXX: start over.
    if [ -f build/clang/CMakeCache.txt ] &&
        ! grep -q '^CMAKE_CXX_COMPILER:.*clang++-20$' build/clang/CMakeCache.txt; then
        rm -rf build/clang
    fi
    cmake -S . -B build/clang -G Ninja \
        -DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20 \
        -DCMAKE_BUILD_TYPE=Release -DYUZU_BUILD_PRESET=handheld -DBUILD_TESTING=OFF -DYUZU_TESTS=OFF -DYUZU_CMD=OFF \
        -DYUZU_ROOM=OFF -DYUZU_ROOM_STANDALONE=OFF -DYUZU_USE_BUNDLED_QT=OFF \
        "-DCMAKE_PREFIX_PATH=$QT_ROOT_DIR" -DYUZU_USE_BUNDLED_SDL3=ON \
        -DVulkanHeaders_FORCE_BUNDLED=ON -DVulkanUtilityLibraries_FORCE_BUNDLED=ON \
        -DENABLE_UPDATE_CHECKER=ON -DLICHII_BUILD_PLATFORM=linux-x86_64 \
        -DUSE_DISCORD_PRESENCE=OFF -DUSE_CCACHE=ON -DYUZU_USE_BUNDLED_OPENSSL=OFF \
        -DDEKUBI_LOG_RELAY_URL=https://dekubi-logs.dekubi-ally.workers.dev -DENABLE_WERROR=OFF
    cmake --build build/clang --target dekubi --parallel "$(nproc)" -- -k 0

    package
}

package() {
    cd "$WORK"
    local version bin out pkg tools
    version=$(tr -d '[:space:]' < VERSION)
    bin=build/clang/bin/dekubi
    test -x "$bin"
    strip "$bin"
    out="$SRC_WIN/releases"
    mkdir -p "$out"

    pkg="$(mktemp -d)/Dekubi_Ally"
    mkdir -p "$pkg"
    cp "$bin" dist/nx2_switches.txt "$pkg/"
    cp -r dist/recipes "$pkg/"
    chmod -R u=rwX,go=rX "$pkg/recipes"
    tar -czf "$out/Dekubi_Ally-v${version}-linux-x86_64.tar.gz" -C "$(dirname "$pkg")" Dekubi_Ally

    tools="$HOME/linuxdeploy"
    mkdir -p "$tools"
    for t in linuxdeploy/linuxdeploy linuxdeploy-plugin-qt/linuxdeploy-plugin-qt; do
        name="$(basename "$t")-x86_64.AppImage"
        [ -x "$tools/$name" ] || curl -fsSL -o "$tools/$name" \
            "https://github.com/linuxdeploy/$(dirname "$t")/releases/download/continuous/$name"
        chmod +x "$tools/$name"
    done
    convert "dekubi.ico[0]" -resize 256x256 "$HOME/dekubi.png"
    printf '%s\n' '[Desktop Entry]' 'Type=Application' 'Name=Dekubi Ally' \
        'Comment=Nintendo Switch and Switch 2 emulator tuned for Ocarina of Time' \
        'Exec=dekubi' 'Icon=dekubi' 'Categories=Game;Emulator;' > "$HOME/dekubi.desktop"
    rm -rf AppDir
    # The precompiler looks for recipes next to /proc/self/exe (usr/bin in the AppImage).
    mkdir -p AppDir/usr/bin && cp -r dist/recipes AppDir/usr/bin/
    # The squashfs stores everything as root: make the folder readable by the player (it was 0700).
    chmod -R u=rwX,go=rX AppDir/usr/bin/recipes
    export APPIMAGE_EXTRACT_AND_RUN=1 QMAKE="$QT_ROOT_DIR/bin/qmake" ARCH=x86_64
    export EXTRA_QT_MODULES=waylandcompositor
    export EXTRA_PLATFORM_PLUGINS='libqwayland-egl.so;libqwayland-generic.so'
    export LDAI_VERSION="v${version}" LDAI_OUTPUT="Dekubi_Ally-v${version}-linux-x86_64.AppImage"
    export OUTPUT="$LDAI_OUTPUT"
    "$tools/linuxdeploy-x86_64.AppImage" --appdir AppDir --executable "$bin" \
        --desktop-file "$HOME/dekubi.desktop" --icon-file "$HOME/dekubi.png" \
        --plugin qt --output appimage
    mv -f "$LDAI_OUTPUT" "$out/"
    ls -la "$out"/Dekubi_Ally-v"${version}"-linux-x86_64.*
}

case "${1:-}" in
deps) deps ;;
build) build ;;
package) package ;;
*) echo "usage: $0 deps|build|package" >&2; exit 2 ;;
esac
