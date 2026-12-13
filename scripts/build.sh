#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build vendor dist
SDK_REV=3f750085caa17ec3a7880f11c11bf4f48cd6a164
if [[ ! -d vendor/MacKernelSDK ]]; then
    curl --fail --location --retry 3 "https://codeload.github.com/acidanthera/MacKernelSDK/zip/$SDK_REV" -o build/sdk.zip
    unzip -q build/sdk.zip -d vendor
    mv "vendor/MacKernelSDK-$SDK_REV" vendor/MacKernelSDK
fi
SDK="$PWD/vendor/MacKernelSDK"
clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined tests/test_registers.cpp -o build/test_registers
./build/test_registers | tee build/register-tests.txt
python3 -m unittest discover -s tests -p 'test_*.py' -v
FLAGS=(-target x86_64-apple-macos14.0 -std=gnu++17 -fapple-kext -mkernel -nostdinc
       -isystem "$SDK/Headers" -Isrc -DKERNEL -DKERNEL_PRIVATE -DAPPLE_KEXT
       -fno-exceptions -fno-rtti -fno-builtin -fno-common -fno-stack-protector
       -fno-asynchronous-unwind-tables -mno-red-zone -Wall -Wextra -Werror -O2)
xcrun clang++ "${FLAGS[@]}" -c src/IntelRSTRemapProbe.cpp -o build/IntelRSTRemapProbe.o
xcrun clang++ "${FLAGS[@]}" -c src/Module.cpp -o build/Module.o
BUNDLE=dist/IntelRSTRemapProbe.kext
mkdir -p "$BUNDLE/Contents/MacOS"
cp src/Info.plist "$BUNDLE/Contents/Info.plist"
xcrun clang++ -target x86_64-apple-macos14.0 -nostdlib -Wl,-kext \
    build/IntelRSTRemapProbe.o build/Module.o -L"$SDK/Library/x86_64" -lkmod \
    -o "$BUNDLE/Contents/MacOS/IntelRSTRemapProbe"
plutil -lint "$BUNDLE/Contents/Info.plist"
file "$BUNDLE/Contents/MacOS/IntelRSTRemapProbe" | tee build/macho.txt
otool -hv "$BUNDLE/Contents/MacOS/IntelRSTRemapProbe" | tee build/macho-headers.txt
nm -u "$BUNDLE/Contents/MacOS/IntelRSTRemapProbe" | tee build/undefined-symbols.txt
if grep -E 'configWrite|ioWrite|setMemoryEnable|setBusMasterEnable|IODMACommand|IOBlockStorage|IOMedia' build/undefined-symbols.txt; then
    echo 'Unexpected write/storage API in the probe' >&2
    exit 1
fi
codesign --force --sign - "$BUNDLE"
codesign --verify --strict "$BUNDLE"
if [[ -x /usr/sbin/kextlibs ]]; then
    if /usr/sbin/kextlibs -undef-symbols "$BUNDLE" > build/kextlibs.txt 2>&1; then
        echo 'kextlibs completed on the build host'
    elif grep -q 'No libraries found' build/kextlibs.txt; then
        echo 'kextlibs has no loose system libraries on this runner; target-kernel dependencies are NOT validated'
    else
        cat build/kextlibs.txt
        exit 1
    fi
fi
cp scripts/Collect-RST.command dist/
cp build/register-tests.txt build/macho.txt build/undefined-symbols.txt dist/
python3 - "$SDK_REV" <<'PY'
import hashlib, json, pathlib, subprocess, sys
root = pathlib.Path('dist')
manifest = {'version': '0.1.0', 'sdk_revision': sys.argv[1],
            'source_commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip(),
            'hardware_validated': False, 'target_kernel_dependencies_validated': False,
            'exposes_block_device': False, 'files': []}
for path in sorted(root.rglob('*')):
    if path.is_file() and path.name != 'build-manifest.json':
        data = path.read_bytes()
        manifest['files'].append({'path': path.relative_to(root).as_posix(), 'size': len(data),
                                  'sha256': hashlib.sha256(data).hexdigest().upper()})
(root / 'build-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
PY
