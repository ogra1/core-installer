#!/bin/sh
# Reproduce third_party/lv_port_linux exactly as vendored in the container.
set -eu
PORT_PIN=a0c3027   # lv_port_linux
LVGL_PIN=e6a0df5   # lvgl submodule pin (already recorded by the port commit)
DEST=third_party/lv_port_linux

git clone https://github.com/lvgl/lv_port_linux.git "$DEST"
git -C "$DEST" checkout "$PORT_PIN"
git -C "$DEST" submodule update --init --recursive   # checks out lvgl @ e6a0df5
git -C "$DEST/lvgl" checkout "$LVGL_PIN"             # enforce pin explicitly

# Strip VCS metadata + non-essential dirs (matches the container tree).
rm -rf "$DEST/.git"
rm -rf "$DEST/lvgl/.git" "$DEST/lvgl/.github" "$DEST/lvgl/demos" \
       "$DEST/lvgl/docs" "$DEST/lvgl/examples" "$DEST/lvgl/idf_component.yml" \
       "$DEST/lvgl/tests" "$DEST/lvgl/zephyr"
