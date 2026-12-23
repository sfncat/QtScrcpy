#!/bin/bash
# QtScrcpy Linux 构建验证脚本（WSL2 Ubuntu）
# 用法：Windows 重启后执行  bash /mnt/d/workgit/QtScrcpy/ci/build_linux_wsl.sh
set -e

REPO=/mnt/d/workgit/QtScrcpy
BUILD=$REPO/build_linux

echo "== [1/4] 安装构建工具链 =="
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq cmake g++ qtbase5-dev qtmultimedia5-dev libqt5x11extras5-dev

echo "== [2/4] 确认工具链 =="
cmake --version | head -1
g++ --version | head -1
qmake --version | head -2

echo "== [3/4] CMake 配置 =="
# QC_CPU_ARCH=x64_linux：与 Windows 构建分开输出目录，避免共享 output/ 时
# 互相覆盖 libQtScrcpyCore.a（静态库不分平台名，被另一平台覆盖后链接必失败）
cmake -S "$REPO" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DQC_CPU_ARCH=x64_linux

echo "== [4/4] 构建 QtScrcpy / QtScrcpyMcp =="
cmake --build "$BUILD" --target QtScrcpy QtScrcpyMcp -j"$(nproc)"

echo "== 构建产物 =="
find "$BUILD" -name "QtScrcpy" -type f 2>/dev/null | head -3
echo "BUILD_OK"
