#!/bin/sh
# Builds AirportItlwm (Sequoia 15.2+) with the RT3290 driver. Needs full Xcode, git and internet.
set -e
cd "$(dirname "$0")"
xcodebuild -version || { echo "Install Xcode from the App Store, open it once, then run:"
    echo "  sudo xcode-select -s /Applications/Xcode.app"; exit 1; }
[ -d itlwm ] || git clone https://github.com/laobamac/itlwm.git
cd itlwm
git checkout -q -f 83c423ec5e9791d4f0a5a42cc97e98133642230a
[ -d MacKernelSDK ] || git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git
cp ../ItlRt3290.cpp AirportItlwm/RT3290_hal.inc
cp ../rt2860reg.h ../firmware.h ../ported.h ../rt2860_ring.h ../rt2860_regs.h AirportItlwm/
cp ../rt2860_ring.cpp AirportItlwm/RT3290_ring.inc
cp ../rt2860_regs.cpp AirportItlwm/RT3290_regs.inc
python3 - <<'PY'
p='AirportItlwm/IOPCIEDeviceWrapper.cpp'; s=open(p, encoding='utf-8').read()
a='#include "ItlIwn.hpp"\n'; assert a in s
s=s.replace(a, a+'#include "RT3290_hal.inc"\n#include "RT3290_ring.inc"\n#include "RT3290_regs.inc"\n')
a='    if (isMatch) {\n'; assert a in s
s=s.replace(a, '    if (!isMatch && ItlRt3290::match(device)) {\n        isMatch = true;\n        fHalService = new ItlRt3290;\n    }\n'+a,1)
open(p,'w', encoding='utf-8').write(s)
import glob
n=0
for f in glob.glob('AirportItlwm/**/*Info.plist', recursive=True):
    t=open(f, encoding='utf-8').read()
    if '0x27238086 ' in t:
        open(f,'w', encoding='utf-8').write(t.replace('0x27238086 ', '0x32901814 0x27238086 ')); n+=1
assert n, 'no Info.plist patched'
PY
rm -rf out
xcodebuild -project itlwm.xcodeproj -scheme AirportItlwm-Sequoia -configuration Release build SYMROOT="$PWD/out" MACOSX_DEPLOYMENT_TARGET=15.2 ARCHS=x86_64 ONLY_ACTIVE_ARCH=NO CODE_SIGNING_ALLOWED=NO > ../build.log 2>&1 || true
grep -E "error:|BUILD|does not contain a scheme" ../build.log || true
K="$(find "$PWD/out" -name AirportItlwm.kext -type d | head -1)"
if [ -n "$K" ] && grep -q "BUILD SUCCEEDED" ../build.log; then
    if grep -q 0x32901814 "$K/Contents/Info.plist"; then echo "BUILT: $K"
    else echo "FAILED: the kext does not list the RT3290. Send build.log"; fi
else
    echo "FAILED: send build.log"
fi
