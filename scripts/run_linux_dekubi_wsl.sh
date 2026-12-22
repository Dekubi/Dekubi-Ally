#!/usr/bin/env bash
# Starts the Linux Dekubi AppImage inside WSL Ubuntu in a normal window (WSLg), for testing the
# Linux build on this PC. WSL has no GPU driver for Vulkan here, so it draws on the CPU (llvmpipe).
export QT_QPA_PLATFORM=xcb APPIMAGE_EXTRACT_AND_RUN=1
unset WAYLAND_DISPLAY
app=$(ls -t "$HOME"/dekubi-test/Dekubi_Ally-v*-linux-x86_64.AppImage 2>/dev/null | head -1)
newest=$(ls -t /mnt/c/Users/User/projects/Fritchii/releases/Dekubi_Ally-v*-linux-x86_64.AppImage 2>/dev/null | head -1)
if [ -n "$newest" ] && { [ -z "$app" ] || [ "$newest" -nt "$app" ]; }; then
    mkdir -p "$HOME/dekubi-test" && cp -f "$newest" "$HOME/dekubi-test/" && app="$HOME/dekubi-test/$(basename "$newest")"
fi
chmod +x "$app"
exec "$app" > /tmp/dekubi_linux.log 2>&1
