# yacs-win32

YACS 的原生 Win32 客户端——纯 C + Win32 SDK，无 webview、无 .NET、无第三方运行时，
目标平台 **Windows 2000 / XP 及以后**（32 位）。

这正是 yacs 网页前端（98.css）所"拟物"的那个时代的真实程序形态。

## 构建

Linux / WSL / MSYS2（推荐，交叉编译 32 位 XP 兼容产物）:

```sh
make          # 需要 i686-w64-mingw32-gcc (mingw-w64-gcc)
```

Windows: 运行 `build.bat`（需要 MinGW-w64），或用 MSVC + `v141_xp` 工具集编译
`src/*.c`（链接 `wininet comctl32 gdi32 user32 shell32 advapi32`）。

产物：`bin/yacs.exe`（约 180KB），仅依赖 XP 自带的系统 DLL：
KERNEL32 / USER32 / GDI32 / COMCTL32 / WININET / msvcrt。

## M1 范围（当前状态）

- 登录窗口：服务器地址 + 昵称 + 密码 + CAPTCHA 图片（stb_image 解码 PNG，
  GDI `StretchDIBits` 绘制）；失败时按服务器 `/?failed=...` 显示红字原因
- 登录后进入房间窗口：
  - 左侧频道列表 + 在线成员列表（REST `/channels`、`/fellows`）
  - 右侧消息区 + 输入框 + Send；历史消息经 `/messages/<id>` 回填（新→旧），
    `Load More` 向上翻页；服务器返回的 HTML body 剥标签显示
  - 双击频道即 `sw_channel` 切换
- 实时通道：自实现的 **Engine.IO v4 / Socket.IO v4 polling** 客户端
  （纯 HTTP 长轮询，XP 没有 WebSocket 也能实时收发）：
  - 心跳事件按 `/api/me` 的 `timeout` 定时发送，维持会话
  - `msg_deliver` 实时上屏；`joining`/`leaving` 更新成员列表
  - 断线自动重连
- 状态栏显示连接状态

## 协议要点（与 yacs 服务端对齐）

| 事项 | 实现 |
|---|---|
| 登录 | `GET /` 抠 `data:image/png;base64` 与 identifier，`POST /auth` 表单；成功解析 handoff 页 `data-token`，失败解析 302 `/?failed=` |
| 鉴权 | REST 用 HTTP Basic `nick:token`；Socket.IO 用 connect 载荷 `{nick, token}` |
| 实时 | `GET/POST /socket.io/?EIO=4&transport=polling&sid=...`，包之间 `0x1E` 分隔；`40` 连接、`42["evt",...]` 事件、`2/3` 心跳 |
| 发消息 | `msg_send` 事件 `{author, token, body, attachments:[]}`，纯 socket 通道 |
| 历史消息 | `/messages/<id>?count&offset`，返回新→旧 |

## 测试

```sh
python3 tests/protocol_smoke.py
```

stdlib-only 的 mock 服务器 + 参考客户端，按 `src/yacsapi.c`/`src/sio.c` 的
同一套时序走完登录 → 握手 → 长轮询 → 发消息 → REST 全流程（14 项断言）。

## 后续里程碑

- M2：管理员操作（建/删/改频道）、BBCode 颜色高亮
- M3：BBCode → RichEdit 富文本渲染、`[ref=id]` 引用气泡
- M4：附件上传/预览（`/cache_upload`）、音效（WAV 资源）
- M5：管理员删消息/踢人、XP 真机验证
