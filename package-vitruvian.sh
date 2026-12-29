#!/bin/sh
# Builds htv_<version>_amd64.deb (run make -f Makefile.vitruvian first). The package installs only on the vos version it
# was built on.
set -e
umask 022   # (the folders in the package must not be group-writable)
cd "$(dirname "$0")"
ver=$(tr -d 'v \r\n' < VERSION)-10
vos=$(dpkg-query -W -f='${Version}' vos)
root=$(mktemp -d)
chmod 755 "$root"
mkdir -p "$root/DEBIAN" "$root/system/apps" "$root/usr/bin" "$root/usr/share/doc/htv"
install -m 755 out-vitruvian/hTV "$root/system/apps/hTV"
ln -s /system/apps/hTV "$root/usr/bin/hTV"
install -m 644 LICENSE "$root/usr/share/doc/htv/copyright"
cat > "$root/DEBIAN/postinst" <<'END'
#!/bin/sh
# a .deb carries no file attributes, and icons and signatures are looked up in them: copied from the resources
resattr -O -o /system/apps/hTV /system/apps/hTV || true
mimeset -f /system/apps/hTV || true
END
chmod 755 "$root/DEBIAN/postinst"
# the entry in the Deskbar's Applications menu
mkdir -p "$root/system/data/deskbar/menu/Applications"
ln -s /system/apps/hTV "$root/system/data/deskbar/menu/Applications/hTV"
cat > "$root/DEBIAN/control" <<EOC
Package: htv
Version: $ver
Architecture: amd64
Maintainer: ablyssx74 <noreply@users.noreply.github.com>
Depends: vos (>= 0.7.0+git250), vos (<< 0.8~), vos-abi-2, libmpv2, libsdl2-2.0-0, libgl1, libegl1, libgl1-mesa-dri, libcurl4t64, libstdc++6
Section: video
Priority: optional
Description: hTV, an audio and video player, for Vitruvian
 Plays files and web addresses with mpv, with a 15-band equalizer, limiter, reverb and chorus.
EOC
dpkg-deb --root-owner-group --build "$root" "htv_${ver}_amd64.deb"
