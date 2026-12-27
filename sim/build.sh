#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
here=$PWD
ws=$here/build
export GNUARMEMB_TOOLCHAIN_PATH=${GNUARMEMB_TOOLCHAIN_PATH:-$(dirname "$(dirname "$(command -v arm-none-eabi-gcc)")")}
test -x "$GNUARMEMB_TOOLCHAIN_PATH/bin/arm-none-eabi-gcc" || { echo "Set GNUARMEMB_TOOLCHAIN_PATH to the Arm GNU toolchain root" >&2; exit 1; }
mkdir -p "$ws"
cd "$ws"
rev=4e66dbffab0d56bca34990519c5d1cdcc98dcf36
if [[ ! -d zephyr/.git ]]; then
    git clone --depth=1 --branch v4.5.1 https://github.com/zephyrproject-rtos/zephyr.git zephyr
fi
[[ $(git -C zephyr rev-parse HEAD) == "$rev" ]] || { echo "Expected Zephyr v4.5.1 ($rev)" >&2; exit 1; }
if [[ ! -x venv/bin/west ]]; then
    python3 -m venv venv
    venv/bin/pip install -r zephyr/scripts/requirements-base.txt
fi
export PATH="$ws/venv/bin:$PATH"
# Local manifest also works inside an existing west workspace.
mkdir -p .west
printf '[manifest]\npath = zephyr\nfile = west.yml\n' > .west/config
for module in cmsis cmsis_6 hal_nordic mbedtls tf-psa-crypto; do
    read -r path revision < <(west list -f '{path} {revision}' "$module")
    if [[ ! -d "$path/.git" || $(git -C "$path" rev-parse HEAD 2>/dev/null) != "$revision" ]]; then
        west update --narrow -o=--depth=1 "$module"
    fi
done
export PATH="$GNUARMEMB_TOOLCHAIN_PATH/bin:$PATH"
export ZEPHYR_BASE="$ws/zephyr"
export ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb
for app in controller central; do
    cmake -S "$here/$app" -B "$ws/$app" -GNinja -DBOARD=nrf52840dk/nrf52840
    cmake --build "$ws/$app" -j4
done
