# Maintainer: Kris Beazley (ablyss) <hTV@epluribusunix.net>
#
# Local/dev PKGBUILD: run `makepkg -si` directly from a checkout of this
# repo (no separate tarball/source download -- it builds straight out of
# the working directory via CMakeLists.txt). pkgver() reads VERSION so it
# never needs hand-editing to match a release; makepkg rewrites the pkgver=
# line below in place if it doesn't already match, which is expected.

# A package gets passed on to other PCs, so it is built for any x86-64 processor, whatever makepkg.conf says.
# For one that uses this processor's own instructions: NATIVE=1 makepkg -si
if [[ ${NATIVE:-0} != 1 ]]; then
    CFLAGS="$(sed -E 's/-m(arch|tune|cpu)=[^ ]+//g' <<<"$CFLAGS") -march=x86-64 -mtune=generic"
    CXXFLAGS="$(sed -E 's/-m(arch|tune|cpu)=[^ ]+//g' <<<"$CXXFLAGS") -march=x86-64 -mtune=generic"
    export CFLAGS CXXFLAGS
fi

pkgname=htv
pkgver=1.3.3
pkgrel=1
pkgdesc="SDL2/libmpv media player with a right-click EQ/Limiter/Reverb/Chorus config window (Qt6, X11/Wayland)"
arch=('x86_64')
url="https://github.com/ablyssx74/hTV"
license=('MIT')
depends=('sdl2' 'mpv' 'ffmpeg' 'curl' 'qt6-base' 'qt6-wayland')
makedepends=('cmake')
source=()
sha256sums=()

pkgver() {
    grep -oP 'v\K[0-9.]+' "$startdir/VERSION"
}

build() {
    cmake --fresh -B build -S "$startdir" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr
    cmake --build build
}

package() {
    DESTDIR="$pkgdir" cmake --install build
    install -Dm644 "$startdir/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
    # A processor without these instructions refuses to start such a program: never pack one by accident.
    if [[ ${NATIVE:-0} != 1 ]] && find "$pkgdir" -type f -exec readelf -n {} + 2>/dev/null | grep -q 'x86-64-v[34]'; then
        echo "error: this package would need a newer processor (x86-64-v3 or v4). The build system's own start files" >&2
        echo "may be built that way: build on a system with generic packages, or use NATIVE=1 for this PC only." >&2
        return 1
    fi
}
