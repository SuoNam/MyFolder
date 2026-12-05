#!/usr/bin/env bash
set -euo pipefail

src=$1
build=$2
qt=$3
output=$4
version=$5
stage=$(mktemp -d)
app="$stage/opt/myfolder"
mkdir -p "$stage/DEBIAN" "$stage/usr/bin" "$stage/usr/share/applications" "$stage/usr/share/icons/hicolor/512x512/apps"
mkdir -p "$app/lib" "$app/plugins" "$app/qml/Qt"

install -m 0755 "$build/appMyFolder" "$app/appMyFolder"
install -m 0644 "$build/libpdfium.so" "$app/libpdfium.so"
install -m 0644 "$build/PDFium-LICENSE" "$app/PDFium-LICENSE"
cp -a "$build/PDFium-Licenses" "$app/"
install -m 0644 "$src/Icons/app.png" "$stage/usr/share/icons/hicolor/512x512/apps/myfolder.png"
for module in QtQml QtQuick QtCore QtNetwork QtWebSockets Assets; do
    if [[ -d "$qt/qml/$module" ]]; then cp -a "$qt/qml/$module" "$app/qml/"; fi
done
cp -a "$qt/qml/Qt/labs" "$app/qml/Qt/"
for kind in platforms xcbglintegrations imageformats iconengines tls platforminputcontexts generic networkinformation; do
    if [[ -d "$qt/plugins/$kind" ]]; then cp -a "$qt/plugins/$kind" "$app/plugins/"; fi
done
shopt -s nullglob
for library in "$qt/lib/"libQt6*.so.6 "$qt/lib/"libicu*.so.[0-9][0-9]; do cp -L "$library" "$app/lib/"; done

cat > "$app/qt.conf" <<'EOF'
[Paths]
Prefix = .
Plugins = plugins
QmlImports = qml
Libraries = lib
EOF
cat > "$stage/usr/bin/myfolder" <<'EOF'
#!/bin/sh
set -eu
export LD_LIBRARY_PATH="/opt/myfolder/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec /opt/myfolder/appMyFolder "$@"
EOF
chmod 0755 "$stage/usr/bin/myfolder"
cat > "$stage/usr/share/applications/myfolder.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=MyFolder
Comment=MyFolder 跨设备文件传输客户端
Exec=/usr/bin/myfolder %u
Icon=myfolder
Terminal=false
Categories=Network;FileTransfer;
StartupNotify=true
StartupWMClass=appMyFolder
MimeType=x-scheme-handler/myfolder;
EOF
cat > "$stage/DEBIAN/control" <<EOF
Package: myfolder-client
Version: $version
Section: net
Priority: optional
Architecture: amd64
Maintainer: MyFolder
Depends: libc6 (>= 2.35), libstdc++6, libgl1, libegl1, libglib2.0-0, libfontconfig1, libdbus-1-3, libx11-6, libx11-xcb1, libxkbcommon0, libxkbcommon-x11-0, libxcb1, libxcb-cursor0, libxcb-icccm4, libxcb-image0, libxcb-keysyms1, libxcb-render-util0, libxcb-shape0, libxcb-randr0, libxcb-xkb1, libxcb-xfixes0, libxcb-shm0, libxcb-glx0, libxcb-util1, libssl3, pkexec
Description: MyFolder desktop client
 Multi-device file transfers with LAN, P2P and server relay.
EOF

export LD_LIBRARY_PATH="$app/lib"
desktop-file-validate "$stage/usr/share/applications/myfolder.desktop"
for binary in "$app/appMyFolder" "$app/libpdfium.so" "$app/plugins/platforms/libqxcb.so"; do
    ldd "$binary" | tee /dev/stderr | awk '/not found/{missing=1} END{exit missing}'
done
QT_QPA_PLATFORM=offscreen "$app/appMyFolder" --version | grep -F "$version"
mkdir -p "$output"
dpkg-deb --build --root-owner-group "$stage" "$output/myfolder-client_${version}_amd64.deb"
test "$(dpkg-deb -f "$output/myfolder-client_${version}_amd64.deb" Version)" = "$version"
