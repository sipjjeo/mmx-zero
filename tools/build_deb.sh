#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
VER=1.3.0
STAGE=out/deb/mmxzero_${VER}_arm64
rm -rf out/deb out/*.deb
mkdir -p "$STAGE/DEBIAN" "$STAGE/usr/share/APPLaunch/applications" "$STAGE/usr/share/APPLaunch/bin" "$STAGE/usr/share/APPLaunch/share/images" out
cp build/mmxzero-arm64 "$STAGE/usr/share/APPLaunch/bin/mmxzero"
cp assets/run-mmxzero "$STAGE/usr/share/APPLaunch/bin/run-mmxzero"
cp assets/mmxzero.desktop "$STAGE/usr/share/APPLaunch/applications/mmxzero.desktop"
cp assets/mmxzero.png "$STAGE/usr/share/APPLaunch/share/images/mmxzero.png"
cp assets/postinst "$STAGE/DEBIAN/postinst"
cp assets/prerm "$STAGE/DEBIAN/prerm"
chmod 755 "$STAGE/usr/share/APPLaunch/bin/mmxzero" "$STAGE/usr/share/APPLaunch/bin/run-mmxzero" "$STAGE/DEBIAN/postinst" "$STAGE/DEBIAN/prerm"
chmod 644 "$STAGE/usr/share/APPLaunch/applications/mmxzero.desktop" "$STAGE/usr/share/APPLaunch/share/images/mmxzero.png"
SIZE=$(du -sk "$STAGE/usr" | cut -f1)
cat > "$STAGE/DEBIAN/control" <<CTRL
Package: mmxzero
Version: ${VER}
Architecture: arm64
Maintainer: Michael He <sipjjeo@users.noreply.github.com>
Installed-Size: ${SIZE}
Depends: libc6 (>= 2.28)
Section: utils
Priority: optional
Homepage: https://github.com/sipjjeo/sticks3-ai-quota-monitor
Description: MMX-Zero for CardputerZero - AI quota monitor, stock ticker, 9-axis IMU compass/HUD and ECO-Zero power management.
 Native fbdev/evdev app (no LVGL dependency) with 6 themes, 1:1 pixel CJK fonts,
 MiniMax/DeepSeek/Kimi/SiliconFlow/OpenRouter quota polling, Tencent stock quotes,
 BMI270/BMM150 Mahony fusion, iOS-style compass, conformal aircraft HUD and Web portal.
CTRL
dpkg-deb --build --root-owner-group "$STAGE" "out/mmxzero_${VER}_arm64.deb"
echo "built out/mmxzero_${VER}_arm64.deb"
