# 无线 ADB 端口查找（端口不是 5555 时）

适用场景：Android 11+ 的「无线调试」端口是随机的，每次开关或重启设备都会变；
只有旧式 `adb tcpip` 模式才固定 5555。目标是拿到 `<ip>:<port>`，然后 `adb connect`。

## 决策顺序

1. **mDNS 发现** —— 首选，零接触，最快
2. **读系统属性** —— 已有 USB 或已建立连接时用，结果永远准
3. **端口扫描** —— mDNS 不干活时的兜底
4. **读屏幕** —— 最后手段，设备页面上直接写着

---

## 1. mDNS 发现

Android 11+ 开着「无线调试」就会在局域网组播 `_adb-tls-connect._tcp` 服务，
adb 客户端 ≥ 30 能直接列出来：

```bash
adb mdns services
# 输出示例（注意 IP:端口 直接给出）：
# adb-ABCDEF123-xyzw   _adb-tls-connect._tcp   192.168.5.42:37123
```

拿到就连：`adb connect 192.168.5.42:37123`。

要点：

- **先跑 `adb mdns check` 确认后端活着**。输出 `ERROR: mdns daemon unavailable` 就说明 mDNS 挂了（常见原因：Edge/Chrome 的 WebRTC 占着 UDP 5353，adb 绑不上），别再等它，直接用下面的 1b 单播查询。
- 没输出再 `adb kill-server && adb start-server` 重试；偶尔要等几秒才冒出来。
- `_adb-tls-pairing._tcp` 是配对码流程的广播，跟 connect 无关，别拿它连。
- 路由器开了 AP 隔离（客户端互相不可见）会吞组播，这条路直接失效。
- 部分设备熄屏久了停止广播；去开发者选项把「无线调试」开关关再开即恢复。
- 不用 adb 也能听组播：Windows/macOS 用 `dns-sd -B _adb-tls-connect._tcp`，Linux 用 `avahi-browse -a`。

### 1b. 单播 mDNS 查询（adb 后端挂了也能用）

原理：mDNS 应答器对**单播**查询（QU 位）也照样回答。所以往设备的 5353 端口直接发一个
DNS 查询包即可，**本机不需要绑 UDP 5353**——浏览器占用与否完全无所谓。
实测对 Android 11+ 设备约 0.6 秒返回端口，实例名 `adb-<序列号>-<后缀>` 顺带给出序列号。
前提：设备开着「无线调试」。

```python
#!/usr/bin/env python3
# adb_mdns_unicast.py — 单播 mDNS 查 adb 无线调试端口
# 用法: python adb_mdns_unicast.py <设备IP>   找到打印端口退出 0，找不到退出 1
import socket, struct, sys

def read_name(data, off):
    labels, jumped = [], False
    while True:
        l = data[off]
        if l == 0:
            off += 1 if not jumped else 0
            break
        if l & 0xC0 == 0xC0:
            ptr = ((l & 0x3F) << 8) | data[off + 1]
            tail, _ = read_name(data, ptr)
            labels.append(tail)
            off += 2
            break
        labels.append(data[off + 1:off + 1 + l].decode("utf-8", "replace"))
        off += 1 + l
    return ".".join(labels), off

def query(ip, timeout=2.5):
    q = b"".join(bytes([len(p)]) + p.encode() for p in "_adb-tls-connect._tcp.local".split(".")) + b"\x00"
    pkt = struct.pack(">HHHHHH", 0, 0, 1, 0, 0, 0) + q + struct.pack(">HH", 12, 0x8001)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    s.sendto(pkt, (ip, 5353))
    out = []
    try:
        while True:
            out.append(s.recvfrom(8192)[0])
    except socket.timeout:
        pass
    return out

def parse(data):
    _, _, qd, an, ns, ar = struct.unpack(">HHHHHH", data[:12])
    off = 12
    for _ in range(qd):
        _, off = read_name(data, off)
        off += 4
    ptr, ports = None, []
    for _ in range(an + ns + ar):
        name, off = read_name(data, off)
        rtype, _, _, rdlen = struct.unpack(">HHIH", data[off:off + 10])
        rd_start = off + 10
        off = rd_start + rdlen
        if rtype == 12 and ptr is None:
            ptr = read_name(data, rd_start)[0]
        elif rtype == 33 and rdlen >= 7:
            ports.append(struct.unpack(">H", data[rd_start + 4:rd_start + 6])[0])
    return ptr, ports

ip = sys.argv[1]
found = False
for data in query(ip):
    ptr, ports = parse(data)
    if ptr:
        print("instance:", ptr)
    for port in ports:
        print("port:", port)
        found = True
sys.exit(0 if found else 1)
```

拿到端口就 `adb connect <ip>:<端口>`。

## 2. 读系统属性

只要还能通过 USB 线或已建立的连接拿到 shell：

```bash
adb shell getprop service.adb.tls.port   # 无线调试模式（Android 11+），输出就是当前端口
adb shell getprop service.adb.tcp.port   # 旧式 adb tcpip 模式（5555）
```

最典型场景：USB 还插着，设备重启后无线端口又变了——这条永远给准数。

## 3. 端口扫描

已知设备 IP、mDNS 失效时，扫高位端口。Android 随机端口基本落在 30000–65535：

```bash
nmap -T4 --open -p 30000-65535 <设备IP>
```

对每个候选端口 `adb connect <ip>:<port>`，能握手成功、`adb devices`
里状态是 `device` 的那个就是真端口。没有 nmap 就用任意语言的 socket
把这段端口连一遍，单 IP 大约几十秒。

## 4. 读屏幕

设置 → 开发者选项 → 无线调试，页面显示「IP 地址和端口」。
设备已在自动化工具（截图 / OCR / 元素列表）手上时，翻到这一页读出来即可。

---

## 排错速查

| 现象 | 原因 / 处理 |
|---|---|
| `adb mdns services` 为空 | 先 `adb mdns check`：报 daemon unavailable → 用 1b 单播查询；设备熄屏/AP 隔离 → 拨一下无线调试开关 |
| `connect` 超时 | 端口已变（重启后必变）→ 重新发现；或设备不在同一网段 |
| 设备显示 `offline` | 先 `adb disconnect` 再重新 connect |
| 之前固定 5555 突然没了 | 设备重启后 tcpip 模式掉回 USB；重插 USB 执行 `adb tcpip 5555` |

## 给自动化工具的建议流程

```
1. adb mdns services        → 有结果就 connect，结束
2. 单播 mDNS 查询脚本(1b)   → mdns 后端挂了（5353 被占）也适用，约 1s 出端口
3. 有 USB/shell 就 getprop  → 有端口号就 connect，结束
4. nmap 扫 30000-65535      → 候选逐个 connect 验证（丢包型设备每口 ~3s）
5. 都不行 → 提示用户在设备上打开「无线调试」页面读出端口
```
