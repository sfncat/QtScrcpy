# QtScrcpy 接口文档：CLI、MCP 与 HTTP API

同一个 `QtScrcpy` 二进制支持四种互斥的运行模式，通过第一个参数区分：

| 模式 | 启动方式 | 用途 |
|------|----------|------|
| GUI | `QtScrcpy`（无参数） | 图形界面，设备管理与投屏 |
| CLI | `QtScrcpy cli <command> [options]` | 脚本/命令行操作设备 |
| MCP | `QtScrcpy mcp` | stdio JSON-RPC 服务器，供 AI 客户端调用 |
| HTTP | `QtScrcpy http [--port N] [--adb path]` | REST 服务，供其它程序/局域网调用 |

CLI/MCP/HTTP 模式不创建 GUI，可在无显示环境（SSH、CI）下运行。

---

## 一、CLI 模式（脚本接口）

### 命令

```text
QtScrcpy cli <command> [options]

commands:
  devices                      列出 adb 设备（serial 与状态）
  connect <ip[:port]>          连接无线设备（不带端口默认 5555）
  install <apk> [serial...]    安装 apk；不带 serial 时安装到所有已连设备
  fix-port <serial>            修正无线设备端口：先 adb connect 重连，
                               再 tcpip 5555，失败则扫描实际端口
  help                         显示帮助

options:
  --adb <path>                 覆盖 adb 可执行文件路径（优先于配置文件）
  --scan-from <port>           fix-port 扫描下界（默认 30000，配合 --scan-to）
  --scan-to <port>             fix-port 扫描上界（默认 65535）
```

### 约定

- **所有输出走 stdout**（包括 adb 的过程日志），可安全重定向与脚本解析。
- `devices` 输出形如 `"serial\tstate"`，例如 `"192.168.5.132:5555\tdevice"`。
- adb 路径解析顺序：`--adb` 选项 → 配置文件 → `QTSCRCPY_ADB_PATH` 环境变量 →
  exe 同目录的 `adb`。

### 示例

```bash
# 列出设备
QtScrcpy cli devices

# 连接无线设备并修正到 5555
QtScrcpy cli connect 192.168.5.132
QtScrcpy cli fix-port 192.168.5.132:39547 --scan-from 30000 --scan-to 65535

# 批量安装
QtScrcpy cli install demo.apk 192.168.5.130:5555 192.168.5.132:5555
```

---

## 二、MCP 模式（AI 客户端接口）

### 启动与接入

```bash
QtScrcpy mcp        # 在 stdin/stdout 上运行 JSON-RPC，Ctrl+C 退出
```

客户端配置示例（Claude Desktop / 其它 MCP 客户端的 `mcpServers` 段）：

```json
{
  "mcpServers": {
    "qtscrcpy": {
      "command": "D:/path/to/QtScrcpy.exe",
      "args": ["mcp"]
    }
  }
}
```

### 协议

- 传输：stdio，每行一个 JSON-RPC 2.0 消息
- `protocolVersion`：`2024-11-05`
- 支持方法：`initialize`、`notifications/initialized`、`tools/list`、`tools/call`
- `serverInfo`：`{"name": "QtScrcpy MCP", "version": "1.0"}`
- `tools/call` 的返回为标准 `{"content":[{"type":"text","text":"<JSON>"}],"isError":bool}`
  信封，`text` 内是工具结果的紧凑 JSON；工具级错误带 `"isError": true`
- adb 路径解析与 CLI 相同（`QTSCRCPY_ADB_PATH` → 配置 → exe 同目录）；
  scrcpy-server 需在 exe 同目录（`QTSCRCPY_SERVER_PATH` 可覆盖）

### 工具一览

| 工具 | 功能 | 必填参数 |
|------|------|----------|
| `list_devices` | 列出已连接设备 | — |
| `wireless_connect` | 无线连接设备 | `address` |
| `fix_port` | 重建 adb reverse 隧道 | `serial`、`port` |
| `batch_install_apk` | 批量安装 apk | `apkPath`、`serials` |
| `start_mirroring` | 启动投屏（弹窗） | `serial` |
| `stop_mirroring` | 停止投屏 | `serial` |

### 工具详情

#### list_devices

执行 `adb devices`，返回在线 serial 列表。

- 参数：无
- 返回：

```json
{"devices": ["192.168.5.130:5555", "8A3X0KS34"], "count": 2}
```

#### wireless_connect

`adb connect <address>`；`address` 不带端口时默认 5555。
注意：设备首次连接弹授权框时，adb 会阻塞等待用户确认（最长约 30s）。

- 参数：

| 参数 | 类型 | 说明 |
|------|------|------|
| `address` | string | `192.168.1.10` 或 `192.168.1.10:37123` |

- 返回：`{"connected": true, "address": "...", "stdout": "connected to ..."}`
- 失败：`{"connected": false, "error": "..."}`

#### fix_port

清理指定端口上的残留 reverse/forward 规则后重建
`adb reverse localabstract:<socketName> tcp:<port>`。

- 参数：

| 参数 | 类型 | 说明 |
|------|------|------|
| `serial` | string | 设备 serial |
| `port` | string | 本地 TCP 端口 |
| `socketName` | string | 可选，设备侧 localabstract 名，默认 `scrcpy` |

- 返回：

```json
{"serial": "...", "port": 27183, "socketName": "scrcpy",
 "reverseRemoved": true, "forwardRemoved": true, "reverseCreated": true}
```

#### batch_install_apk

对 serials 逐台串行执行 `adb install -r`（单台超时 120s）。

- 参数：

| 参数 | 类型 | 说明 |
|------|------|------|
| `apkPath` | string | apk 文件的绝对路径 |
| `serials` | array | 目标设备 serial 列表 |

- 返回：

```json
{"apkPath": "C:/demo.apk", "total": 2, "success": 2,
 "results": [{"serial": "...", "success": true, "stdout": "Success", "stderr": ""}]}
```

#### start_mirroring

推送 scrcpy-server 并打开投屏窗口，等待 `deviceConnected` 回调（30s 超时）。
该工具会真正弹出投屏窗口，适用于有显示器的环境。

- 参数：

| 参数 | 类型 | 说明 |
|------|------|------|
| `serial` | string | 设备 serial |
| `port` | string | 可选，本地端口（缺省自动分配） |
| `maxSize` | integer | 可选，视频最大边长，如 1920 |
| `bitRate` | integer | 可选，视频码率 bps，如 8000000 |
| `maxFps` | integer | 可选，帧率上限，如 60 |
| `useReverse` | boolean | 可选，默认 true（reverse 隧道） |

- 返回：

```json
{"serial": "...", "started": true, "deviceName": "Pixel 7", "size": "1080x2400"}
```

#### stop_mirroring

- 参数：`serial`
- 返回：`{"serial": "...", "stopped": true}`

### 调试方法

直接在终端行式对话即可验证（每行一条请求）：

```bash
$ QtScrcpy mcp
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"list_devices","arguments":{}}}
```

---

## 三、HTTP API（服务模式）

### 启动

```bash
QtScrcpy http                    # 监听 0.0.0.0:28080
QtScrcpy http --port 8080        # 指定端口
QtScrcpy http --adb /usr/bin/adb # 覆盖 adb 路径
```

典型部署：在常开机器上后台运行，局域网内其它程序/脚本调用它完成无线 adb
设备接入（发现端口并修复到 5555），无需各自装 adb。

- 响应均为 `application/json`，带 `Access-Control-Allow-Origin: *`（浏览器可直接调用）
- `Connection: close`，一请求一连接
- 无鉴权，请勿暴露到公网
- 面向调用方的实用指南（部署实例地址、多语言示例、典型场景、排错）见
  [HTTP_API.md](HTTP_API.md)

### 路由

#### GET /health

```json
{"ok": true, "service": "QtScrcpy HTTP API", "version": "1.0"}
```

#### GET /devices

```json
{"ok": true, "count": 2, "devices": [
  {"serial": "192.168.5.132:5555", "state": "device"},
  {"serial": "2SX0224406002807", "state": "device"}
]}
```

#### POST /connect

body：`{"address": "192.168.5.132"}`（不带端口默认 5555）

```json
{"connected": true, "address": "192.168.5.132:5555", "stdout": "connected to 192.168.5.132:5555"}
```

#### POST /fix-port（核心服务）

无线设备端口发现+修复全流程，按 docs/ADB_PORT.md 决策顺序执行：
已连接检查 → adb mDNS → 单播 mDNS → 连 5555 → 扫描 30000-65535 →
连接实际端口 → `tcpip 5555` 修复 → 验证 5555。全程异步，扫描最坏情况
约 30-60s，客户端请设置足够超时。

body：

| 参数 | 类型 | 说明 |
|------|------|------|
| `ip` | string | 设备 IP，必填 |
| `scanFrom` | int | 可选，扫描下界，默认 30000 |
| `scanTo` | int | 可选，扫描上界，默认 65535 |

成功（200）：

```json
{"ok": true, "connected": true, "fixed": true, "serial": "192.168.5.132:5555",
 "foundPort": 39547, "via": "fixed", "steps": ["check adb devices", ...]}
```

- `fixed`：是否成功把端口修回 5555（设备不支持 tcpip 时为 false，
  `serial` 给出当前可用的实际端口）
- `via`：`already-connected`（本来就连着）/ `port5555`（直接 5555 可用）/
  `fixed`（扫描发现后修复成功）/ `tcpip-failed` 等回退原因
- `steps`：每一步的执行记录，便于排查

失败（502）：`{"ok": false, "connected": false, "error": "no open port found on ...", "steps": [...]}`
设备正在等授权确认时 error 为 `waiting for authorization on <ip>:<port>, please confirm on the device`。

并发：同一时刻只允许一个 fix-port 任务（单飞行），进行中再请求返回
409 `{"error": "a fix-port task is already running, try later"}`。

### 调用示例

```bash
curl http://192.168.5.222:28080/health
curl http://192.168.5.222:28080/devices
curl -X POST http://192.168.5.222:28080/fix-port -H "Content-Type: application/json" \
     -d '{"ip": "192.168.5.132"}'
```

---

## 四、GUI 的接口约定

GUI 模式没有 IPC/API 接口，但以下环境变量影响所有模式：

| 环境变量 | 作用 |
|----------|------|
| `QTSCRCPY_ADB_PATH` | adb 可执行文件路径 |
| `QTSCRCPY_SERVER_PATH` | scrcpy-server jar 路径 |
| `QTSCRCPY_CONFIG_PATH` | 配置目录（默认用户 AppData） |
| `QTSCRCPY_DEFAULT_KEYMAP_PATH` | 内置按键映射模板目录 |

配置/数据落盘位置：`<AppData>/config/config.ini`（应用配置）与
`<AppData>/config/userdata.ini`（昵称、设备记忆、IP/端口历史等用户数据）。
