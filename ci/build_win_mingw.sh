#!/usr/bin/env bash
# QtScrcpy Windows MinGW 构建验证脚本
# 前置：uv sync 完成、.qt 下已装 Qt 5.15.2 mingw810_64 与 MinGW81 工具
# 用法：bash ci/build_win_mingw.sh
set -e

ROOT="D:/workgit/QtScrcpy"
MINGW_BIN="$ROOT/.qt/tools/mingw810_64/bin"
QT_DIR="$ROOT/.qt/5.15.2/mingw81_64"
BUILD="$ROOT/build_win2"

export PATH="$MINGW_BIN:$PATH"

echo "== [1/3] 工具链 =="
"$MINGW_BIN/g++.exe" --version | head -1
uv run cmake --version | head -1

echo "== [2/3] CMake 配置（MinGW Makefiles）=="
uv run cmake -S "$ROOT" -B "$BUILD" \
    -G "MinGW Makefiles" \
    -DCMAKE_PREFIX_PATH="$QT_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="$MINGW_BIN/gcc.exe" \
    -DCMAKE_CXX_COMPILER="$MINGW_BIN/g++.exe" \
    -DCMAKE_MAKE_PROGRAM="$MINGW_BIN/mingw32-make.exe" \
    -DCMAKE_RC_COMPILER="$MINGW_BIN/windres.exe" \
    -DCMAKE_RC_FLAGS="-I$ROOT/ci/rcshim -I$MINGW_BIN/../x86_64-w64-mingw32/include -I$ROOT/QtScrcpy/res"

# windres 的内部 gcc 预处理本身没问题（能解析 #include "winres.h"），
# 唯一的问题是 RC_DEFINES 里 -DVERSION_RC_STR=0.0.0 的值非法（无引号双点）。
# 方案：生成包装 rc（#define 宏 + #include 原文件），并从 windres 命令行
# 移除 $(RC_DEFINES)，让 windres 用自己的 gcc 展开包装文件
APP_VERSION=$(cat "$ROOT/QtScrcpy/appversion" | tr -d '\r\n')
MAJOR=$(echo "$APP_VERSION" | cut -d. -f1)
MINOR=$(echo "$APP_VERSION" | cut -d. -f2)
PATCH=$(echo "$APP_VERSION" | cut -d. -f3)
mkdir -p "$BUILD/QtScrcpy/res"
cat > "$BUILD/QtScrcpy/res/QtScrcpy_pp.rc" <<EOF
#define VERSION_MAJOR $MAJOR
#define VERSION_MINOR $MINOR
#define VERSION_PATCH $PATCH
#define VERSION_RC_STR "$APP_VERSION"
#include "QtScrcpy.rc"
EOF

# build.make 的 windres 命令行改为编译包装 rc，并移除 $(RC_DEFINES)
# 注意：必须替换完整绝对路径（正反斜杠都兼容），只替换尾段会把前缀
# D:\workgit\QtScrcpy\ 和替换结果拼成翻倍路径；替换成相对命令行 cd
# 目录（build_win2\QtScrcpy）的路径 res/QtScrcpy_pp.rc
sed -i "/windres/s|D:[/\\\\]workgit[/\\\\]QtScrcpy[/\\\\]QtScrcpy[/\\\\]res[/\\\\]QtScrcpy\\.rc|res/QtScrcpy_pp.rc|g; /windres/s|\\\$(RC_DEFINES) ||g" \
    "$BUILD/QtScrcpy/CMakeFiles/QtScrcpy.dir/build.make"

# windres 按 CWD 解析 rc 里的相对资源路径（QtScrcpy.ico），
# 编译命令的 CWD 是 build_win/QtScrcpy；MSVC 按 rc 文件目录解析，
# 这里补一份副本让 windres 找得到
cp "$ROOT/QtScrcpy/res/QtScrcpy.ico" "$BUILD/QtScrcpy/QtScrcpy.ico"

echo "== [3/3] 构建 QtScrcpy / QtScrcpyMcp =="
uv run cmake --build "$BUILD" --target QtScrcpy QtScrcpyMcp -j8

echo "== 构建产物 =="
find "$BUILD" -name "QtScrcpy*.exe" -type f 2>/dev/null | head -3
echo "BUILD_OK"
