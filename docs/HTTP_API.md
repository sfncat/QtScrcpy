# QtScrcpy HTTP API 调用文档

无线 adb 设备接入服务：给一个设备 IP，自动完成端口发现并修复到 5555，
供局域网内其它程序/脚本调用，调用方无需安装 adb。

- 接口规范细节（协议层）见 [MCP_API.md](MCP_API.md) 的 HTTP 章节；
  本文面向调用方，以实例和场景为主。
- ⚠️ 无鉴权，仅限局域网使用，勿暴露公网。

## 当前部署实例

| 项目 | 值 |
|------|-----|
| 地址 | `http://192.168.5.222:22201`（linux222，systemd 常驻） |
| 服务管理 | linux222 上 `sudo systemctl restart/stop qtscrcpy-http`，日志 `journalctl -u qtscrcpy-http -f` |
| 设备要求 | 设备与 192.168.5.x 同局域网，已开启无线调试（Android 11+）或 tcpip 模式 |

## 快速开始

```bash
# 1. 确认服务活着
curl http://192.168.5.222:22201/health

# 2. 把一台设备接入并修复到 5555
curl -X POST http://192.168.5.222:22201/fix-port \
     -H "Content-Type: application/json" \
     -d '{"ip": "192.168.5.132"}'

# 3. 查看当前接入的设备
curl http://192.168.5.222:22201/devices
```

## 接口明细

### GET /health

存活检查，无参数。

```json
{"ok": true, "service": "QtScrcpy HTTP API", "version": "1.0"}
```

### GET /devices

列出服务端 adb 已连接的设备。

```json
{"ok": true, "count": 2, "devices": [
  {"serial": "192.168.5.132:5555", "state": "device"},
  {"serial": "2SX0224406002807", "state": "device"}
]}
```

`state` 取值：`device`（正常）/ `offline` / `unauthorized`（设备上授权框未确认）。
判断某设备是否可用：serial 匹配且 `state == "device"`。

### POST /connect

简单连接，不做端口发现。`address` 不带端口默认 5555。

请求：`{"address": "192.168.5.132"}`

```json
{"connected": true, "address": "192.168.5.132:5555", "stdout": "connected to 192.168.5.132:5555"}
```

失败时 `connected:false` + `error`（HTTP 502）；缺 `address` 返回 400。

### POST /fix-port（核心）

完整接入流程，按顺序自动执行：

```
已连接检查 → adb mDNS 发现 → 单播 mDNS 查询 → 直连 5555
→ 扫描 30000-65535 → 连接实际端口 → tcpip 5555 修复 → 验证 5555
```

请求参数：

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `ip` | string | 是 | 设备 IP，如 `"192.168.5.132"` |
| `scanFrom` | int | 否 | 扫描下界，默认 30000 |
| `scanTo` | int | 否 | 扫描上界，默认 65535 |

成功（HTTP 200）：

```json
{
  "ok": true, "connected": true, "fixed": true,
  "serial": "192.168.5.132:5555", "foundPort": 39547, "via": "fixed",
  "steps": ["check adb devices", "adb mdns services", "..."]
}
```

字段解读：

| 字段 | 含义 |
|------|------|
| `ok` / `connected` | 流程成功且设备可用 |
| `fixed` | 是否已修到 5555；`false` 时用 `serial` 里给出的实际端口 |
| `serial` | 最终可用的设备 serial（调用投屏/安装等用这个） |
| `via` | 走的路径：`already-connected`（本来就连着，秒回）<br>`port5555`（5555 直连可用）/ `connect`（连接的 5555）<br>`fixed`（扫描发现后修复成功）/ `tcpip-failed`、`5555-connect-failed`（回退到实际端口） |
| `foundPort` | 发现的原始端口 |
| `steps` | 每步执行记录，排障用 |

失败（HTTP 502）：`{"ok": false, "connected": false, "error": "...", "steps": [...]}`
常见 `error`（**前两条是终态**，重试无意义，需先在设备上处理）：

| error 内容 | 含义 / 处理 |
|------------|-------------|
| `waiting for authorization on <ip>:<port>, please confirm on the device` | 设备弹了授权框没点确认——**终态，不会重扫**（避免向手机反复刷弹框）。在手机上点"允许（一律允许）"后重新调用 |
| `no open port found on <ip> (...)` | 全范围没扫到开放端口——设备不在网内 / 没开无线调试 |
| `<N> connect attempts all failed on unresponsive ports, giving up` | 连续撞到无响应假端口（connect 尝试达上限 8 次）——设备状态异常，检查后重试 |
| `fix-port timed out after 150s, aborted to free the task slot` | 全流程死线兜底——不会独占任务槽，稍后重试 |
| `a fix-port task is already running` (HTTP 409) | 上一个任务还没跑完，稍后重试 |

### 错误码汇总

| HTTP | 场景 |
|------|------|
| 200 | 成功 |
| 400 | 参数缺失/非法 |
| 404 | 路径错误 |
| 405 | 请求方法不对 |
| 409 | fix-port 单飞行占用中 |
| 502 | adb 操作失败（body 里有 error 详情） |

### 超时与并发

- `/fix-port` 全流程最坏情况约 **60-90s**（全范围扫描无结果时），客户端超时
  请设 **≥120s**；设备在线时通常 2-15s 返回
- fix-port 同时只跑一个任务；排队建议由调用方自己做（收到 409 后等待重试）
- 其余接口秒级返回（/connect 设备等授权时最长约 30s）

## 调用示例

### curl（见上文）

### Python

```python
import requests

BASE = "http://192.168.5.222:22201"

def fix_port(ip: str, timeout: int = 120) -> dict:
    r = requests.post(f"{BASE}/fix-port", json={"ip": ip}, timeout=timeout)
    data = r.json()
    if r.status_code == 409:                      # 单飞行占用，等待重试
        raise RuntimeError("service busy, retry later")
    if not data.get("ok"):
        raise RuntimeError(data.get("error", "fix-port failed"))
    return data

result = fix_port("192.168.5.132")
print(result["serial"], "fixed:", result["fixed"])

# 批量接入（串行，服务端单飞行）
for ip in ["192.168.5.132", "192.168.5.133"]:
    try:
        r = fix_port(ip)
        print(ip, "->", r["serial"])
    except Exception as e:
        print(ip, "FAILED:", e)
```

### JavaScript / Node

```js
const BASE = "http://192.168.5.222:22201";

async function fixPort(ip) {
  const resp = await fetch(`${BASE}/fix-port`, {
    method: "POST",
    headers: {"Content-Type": "application/json"},
    body: JSON.stringify({ip}),
    signal: AbortSignal.timeout(120_000),   // 全流程可能较慢
  });
  if (resp.status === 409) throw new Error("service busy");
  const data = await resp.json();
  if (!data.ok) throw new Error(data.error);
  return data;
}

fixPort("192.168.5.132")
  .then(r => console.log(r.serial, "fixed:", r.fixed))
  .catch(e => console.error(e.message));
```

### PowerShell

```powershell
$base = "http://192.168.5.222:22201"

# 接入设备
$resp = Invoke-RestMethod -Method Post -Uri "$base/fix-port" `
    -ContentType "application/json" `
    -Body '{"ip": "192.168.5.132"}' -TimeoutSec 120
$resp.serial; $resp.fixed

# 设备列表
Invoke-RestMethod -Uri "$base/devices" | ConvertTo-Json -Depth 5
```

## 典型场景

### 场景一：首次接入新电脑控制的设备

设备第一次被这台服务控制时会弹授权框：

1. 调用 `/fix-port`；服务在 connect 挂起期间会轮询设备授权状态，一旦检测到
   `unauthorized` 即返回 `waiting for authorization` 终态提示（不会反复重扫
   刷弹框）
2. 让设备主人在手机上点"允许（一律允许此网络/此电脑）"
3. 重新调用 `/fix-port`，拿到 `serial`（通常 `ip:5555`）
4. 之后该设备掉线重连**不再弹框**，直接 `already-connected` 或自动修复

保护机制：即使遇到异常设备，connect 尝试上限 8 次 + 全流程 150s 死线，
任务槽必然释放，不会出现持续 409。

### 场景二：设备掉线恢复

设备重启/休眠后端口变化，重新调一次 `/fix-port` 即可——服务会重新发现
端口并修复到 5555（若设备支持），返回后用 `serial` 操作。

### 场景三：只查在线状态

不想触发接入流程时用 `/devices`，按 serial 前缀匹配你的 IP、检查
`state == "device"`。

## 排障

1. `curl /health` 不通：服务没跑——到 linux222 上
   `systemctl status qtscrcpy-http`，日志 `journalctl -u qtscrcpy-http -f`
2. `/fix-port` 的 `steps` 记录了完整决策过程，卡在哪一步一目了然
   （例：`unicast mdns found port 35729` → `connect 35729 failed` →
   `scan 35730-65535` → `scan found open port 5555`）
3. 反复 `waiting for authorization`：手机端"一律允许"没勾，或adb 授权列表
   需要在开发者选项里撤销后重来
4. 409 频繁：说明有别的调用方在跑 fix-port，调用方之间加排队/重试间隔
