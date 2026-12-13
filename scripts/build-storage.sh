#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build-storage vendor dist-storage
SDK_REV=3f750085caa17ec3a7880f11c11bf4f48cd6a164
if [[ ! -d vendor/MacKernelSDK ]]; then
    curl --fail --location --retry 3 "https://codeload.github.com/acidanthera/MacKernelSDK/zip/$SDK_REV" -o build-storage/sdk.zip
    unzip -q build-storage/sdk.zip -d vendor
    mv "vendor/MacKernelSDK-$SDK_REV" vendor/MacKernelSDK
fi
SDK="$PWD/vendor/MacKernelSDK"
clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined tests/test_nvme_protocol.cpp -o build-storage/test_nvme_protocol
./build-storage/test_nvme_protocol | tee dist-storage/protocol-tests.txt
python3 -m unittest discover -s tests -p 'test_*.py' -v
FLAGS=(-target x86_64-apple-macos14.0 -std=gnu++17 -fapple-kext -mkernel -nostdinc
       -isystem "$SDK/Headers" -Istorage -DKERNEL -DKERNEL_PRIVATE -DAPPLE_KEXT
       -fno-exceptions -fno-rtti -fno-builtin -fno-common -fno-stack-protector
       -fno-asynchronous-unwind-tables -mno-red-zone -Wall -Wextra -Werror -O2)
xcrun clang++ "${FLAGS[@]}" -c storage/IntelRSTNVMe.cpp -o build-storage/IntelRSTNVMe.o
xcrun clang++ "${FLAGS[@]}" -c storage/Module.cpp -o build-storage/Module.o
BUNDLE=dist-storage/IntelRSTNVMe.kext
mkdir -p "$BUNDLE/Contents/MacOS"
cp storage/Info.plist "$BUNDLE/Contents/Info.plist"
xcrun clang++ -target x86_64-apple-macos14.0 -nostdlib -Wl,-kext \
    build-storage/IntelRSTNVMe.o build-storage/Module.o -L"$SDK/Library/x86_64" -lkmod \
    -o "$BUNDLE/Contents/MacOS/IntelRSTNVMe"
plutil -lint "$BUNDLE/Contents/Info.plist"
file "$BUNDLE/Contents/MacOS/IntelRSTNVMe" | tee dist-storage/macho.txt
nm -u "$BUNDLE/Contents/MacOS/IntelRSTNVMe" | tee dist-storage/undefined-symbols.txt
codesign --force --sign - "$BUNDLE"
codesign --verify --strict "$BUNDLE"
python3 - "$SDK_REV" <<'PY'
import hashlib, json, pathlib, subprocess, sys
root = pathlib.Path('dist-storage')
manifest = {'version': '0.1.0', 'sdk_revision': sys.argv[1],
            'source_commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip(),
            'hardware_validated': False, 'target_kernel_dependencies_validated': False,
            'implements_block_storage': True, 'implements_read_write': True,
            'automatic_partitioning_or_formatting': False, 'files': []}
for path in sorted(root.rglob('*')):
    if path.is_file() and path.name != 'storage-manifest.json':
        data = path.read_bytes()
        manifest['files'].append({'path': path.relative_to(root).as_posix(), 'size': len(data),
                                  'sha256': hashlib.sha256(data).hexdigest().upper()})
(root / 'storage-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
PY
