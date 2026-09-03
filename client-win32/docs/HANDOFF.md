# yacs-win32 开发备忘录（Handoff / 项目记忆）

> 本文档记录 `client-win32` 子项目的全部设计决策、协议结论与规划，
> 供开发环境迁移（例如转移到 Windows）后继续开发使用。
> 最后更新：M1 完成时（详见文末「里程碑状态」）。

---

## 1. 项目定位

YACS 网页前端用 98.css 刻意"拟物"成 Windows 98 程序的样子。
本子项目做的是它的镜像：**一个货真价实的 Win9x 时代形态的原生客户端**，
用纯 C + Win32 SDK 编写，连回现有 YACS 服务器。

硬性约束（不可妥协）：

- **不依赖 webview / 浏览器内核 / .NET / 任何运行时 DLL**
- **必须能在 Windows 2000 / XP 上运行**（32 位）
- 只依赖系统自带组件；第三方库仅允许"单文件、纯 C、无系统依赖"类型

## 2. 技术选型及其理由（已定，勿反复）

| 维度 | 决策 | 理由 / 备注 |
|---|---|---|
| 语言 | C99 + 纯 Win32 SDK（`CreateWindowEx` + 消息循环，无框架） | 兼容性天花板最高，产物小 |
| JSON | **cJSON v1.7.18**（`third_party/cJSON.c/.h`，MIT） | 用户明确要求用久经考验的库而非手写 |
| 图像解码 | **stb_image.h**（`third_party/`，public domain，仅启用 PNG） | 验证码 PNG、未来消息图片预览；配合 GDI `StretchDIBits`，**刻意不用 GDI+/COM**，XP 兼容性更好 |
| HTTP | **WinInet**（系统自带） | XP 上唯一现实选择；自动处理 chunked 等 |
| 实时通道 | 自实现 **Engine.IO v4 / Socket.IO v4 polling**（见 §4） | XP 无 WebSocket API，但 polling 就是纯 HTTP GET/POST |
| 富文本（M3） | RichEdit 2.0（`RICHED20.DLL`，XP 内置） | 渲染 BBCode 粗/斜/引用/颜色 |
| 音效（M4） | `winmm` `PlaySound` + WAV 资源 | 服务器音效是 mp3，需转 WAV 打进资源；XP 的 PlaySound 不认 mp3 |
| 视频/音频播放（M4+） | 不内嵌播放，`ShellExecute` 交系统播放器 | 避免引入 ffmpeg 等重依赖（用户确认的取舍） |
| 控件版本 | comctl32 **v5**，**不做** v6 manifest | v6 主题会破坏 Win9x 视觉风格 |
| 字体 | `DEFAULT_GUI_FONT` / `SPI_GETNONCLIENTMETRICS`（MS Sans Serif） | 与 98.css 打包的 "Pixelated MS Sans Serif" 同源 |

### 关键的 XP 兼容性坑（已踩过）

1. **UCRT 问题（最重要）**：新工具链默认链接 `api-ms-win-crt-*.dll`（UCRT），
   XP 上不存在这些 DLL。构建时**必须**加 `-mcrtdll=msvcrt-os` 强制链接经典
   `msvcrt.dll`。验证方法：`objdump -p bin/yacs.exe | grep "DLL Name"`，
   合格标准是只出现 KERNEL32/USER32/GDI32/COMCTL32/WININET/msvcrt。
2. **API 白名单**：只用 `_WIN32_WINNT=0x0501` 以下可用的 API。
   例如 `GetTickCount64`（Vista+）已换成 `GetTickCount`（49 天回绕对心跳计时无影响）。
3. PE 头保持子系统 4.0（MinGW 默认即如此，勿改）。

## 3. 代码结构（M1 完成态，约 2700 行）

```
client-win32/
├── Makefile               # Linux/WSL/MSYS2 交叉编译（i686-w64-mingw32-gcc）
├── build.bat              # Windows 下转发到 make/mingw32-make
├── README.md              # 用户向说明
├── docs/HANDOFF.md        # 本文档
├── src/
│   ├── main.c             # WinMain、消息循环（Tab 键经 IsDialogMessageA 转发）
│   ├── gui.h              # 窗口类注册、WM_APP 消息号、creds_t 全局凭据
│   ├── login.c            # 登录窗（服务器/昵称/密码/验证码/错误红字）
│   ├── imgview.c          # CAPTCHA 控件：stb_image 解码 + StretchDIBits 绘制
│   ├── room.c             # 房间窗：频道/成员列表、消息区、输入、状态栏、worker 线程
│   ├── sio.c/.h           # Engine.IO/Socket.IO polling 客户端（双线程）
│   ├── yacsapi.c/.h       # 登录握手 + Basic 认证 REST（cJSON）
│   ├── http.c/.h          # WinInet 封装（线程安全 abort、超时、redirect URL）
│   └── util.c/.h          # sbuf 动态缓冲、base64、URL 编解码、HTML→文本、JSON 转义
├── tests/protocol_smoke.py  # stdlib-only mock 服务器 + 参考客户端（14 项断言）
└── third_party/             # cJSON.c/.h、stb_image.h（勿修改）
```

### 线程与消息模型（约定，后续开发必须遵守）

- **任何 UI 访问只发生在 UI 线程**。工作线程一律 `PostMessage` 回主窗口：
  - 登录窗：`WM_APP_CAPTCHA` / `WM_APP_LOGIN`（`gui.h`，wParam=ok，lParam=堆指针或错误串）
  - 房间窗：`WM_APP_SIO_CONN/DISC`、`WM_APP_SIO_EV`（lParam=`sio_event*`，UI 侧 `sio_event_free`）、
    `WM_APP_CHANNELS` / `WM_APP_MSGS` / `WM_APP_FELLOWS`（lParam=`cJSON*`，UI 用完 `cJSON_Delete`）
  - **内存所有权随消息转移**，接收方负责释放——新功能照此办理。
- sio 客户端内部：GET 长轮询线程 + POST 泵线程，队列经 CRITICAL_SECTION 保护，
  唤醒用 auto-reset Event。`sio_stop` 通过 `http_abort()`（关闭共享 InternetOpen 句柄）
  解救阻塞中的 WinInet 调用。
- REST 拉取（频道/消息/成员）由 room.c 的临时 worker 线程发起（一次性线程，完事即退）。

### 控件 ID 与窗口（room.c / login.c）

- 控件 ID：`IDC_CLIST=2001`（频道）`IDC_FLIST=2002`（成员）`IDC_MSG=2003`
  `IDC_INPUT=2004` `IDC_SEND=2005` `IDC_REFRESH=2006` `IDC_LOADMORE=2007`
  `IDC_STATUSBAR=2008`（新增控件从 2009 起）
- 窗口类名：`YACSLogin`、`YACSRoom`、`YACSCaptchaView`

## 4. YACS 协议结论（从 app/app.py、room.js 逆向确认，M1 已验证）

### REST（HTTP Basic，用户名=nick，密码=token）

| 端点 | 说明 |
|---|---|
| `GET /` | 登录页：抠 `<img class="captcha-img" src="data:image/png;base64,...">` 和 `<input type="hidden" name="identifier" value="UUID">` |
| `POST /auth` | form 表单 `nick/phrase/captcha/identifier`。成功返回 handoff 页（body 含 `data-nick`/`data-token`）；失败 302 → `/?failed=原因`（空格以 `+` 编码） |
| `GET /api/me` | `{"user":{"nick","role","timeout":...}}`——**timeout 字段就是心跳间隔**（ms） |
| `GET /channels` | 频道数组（含 id/name/is_admin） |
| `GET /fellows` | `{"fellows":[...]}` 当前频道在线成员 |
| `GET /messages/<id>?count&offset` | 历史消息，**新→旧排序**；字段 `id/author/datetime(ms)/body/attachments[]`；body 是服务器 HTML 化后的文本（客户端剥标签显示） |

### Socket.IO（仅 polling 传输，`?EIO=4&transport=polling&t=<tick>[&sid=...]`）

握手与包格式（包与包之间用 `0x1E` 分隔）：

1. `GET`（无 sid）→ `0{"sid":...,"pingInterval":...,"pingTimeout":...,"upgrades":[]}`
2. `POST 40{"nick":...,"token":...}` → 命名空间连接（带凭据，**不用** Basic 头）
3. `GET`（带 sid）→ 先收 engine.io ping `2`，必须尽快 `POST 3`（pong）；
   随后收到命名空间 ack `40{...}`
4. 之后一直挂 `GET` 长轮询收事件：`42["事件名",{载荷}]`
5. 发送即 `POST` 包体 `42["事件名",{...}]`（多个包可一次 POST，`0x1E` 分隔）

业务事件（room.js 确认）：

| 事件 | 方向 | 载荷要点 |
|---|---|---|
| `msg_send` | 出 | `{author, token, body, attachments:[]}`——**发消息只有 socket 通道，没有 REST** |
| `msg_deliver` | 入 | 消息对象（同 REST 消息字段） |
| `heartbeat` | 出 | `{nick, token}`，按 `/api/me` 的 timeout 定时，维持会话不超时 |
| `sw_channel` | 出 | `{channel, nick, token}` 切频道 |
| `joining`/`leaving` | 入 | 成员上下线 |
| `msg_delete`/`kicked`/`channel_updated` | 入 | M2/M5 处理 |

> 测试保障：`tests/protocol_smoke.py` 用 mock 服务器把以上时序全部走了一遍
> （14/14 通过）。**改动 sio.c/yacsapi.c 后必须重跑此测试**：
> `python3 tests/protocol_smoke.py`

## 5. 构建方法

### Linux / WSL / MSYS2（现状）

```sh
cd client-win32
make        # 需要 i686-w64-mingw32-gcc（Arch: pacman -S mingw-w64-gcc）
python3 tests/protocol_smoke.py   # 协议测试
```

产物 `bin/yacs.exe`（约 182KB）。

### 迁移到 Windows 后的选项

1. **MSYS2（最省事）**：`pacman -S mingw-w64-i686-gcc make`，然后直接 `make`。
   Makefile 里的 `-mcrtdll=msvcrt-os` 继续生效。
2. **MinGW-w64 独立发行版**（如 winlibs i686）：把 Makefile 的 `CC`/`WINDRES`
   改成本地 `gcc`/`windres` 即可，其余不变；`build.bat` 会自动调
   `mingw32-make`/`make`。
3. **MSVC（保真度最高的 XP 方案）**：
   - Visual Studio 2019 + **v141_xp 工具集**（单独组件里勾选
     "适用于 v141 生成工具的 C++ Windows XP 支持"）
   - 新建空项目，加入 `src/*.c` 与 `third_party/cJSON.c`
   - 预处理器定义：`_WIN32_WINNT=0x0501;WINVER=0x0501`
   - 链接器附加依赖：`wininet.lib comctl32.lib gdi32.lib user32.lib shell32.lib advapi32.lib`
   - 子系统 Windows；`/MT` 静态 CRT（MSVC 静态 CRT 本身支持 XP，无 UCRT 问题）

### 构建后自检（无论哪种工具链）

```sh
objdump -p bin/yacs.exe | grep -E "DLL Name|Subsystem"
# 必须只有: COMCTL32 GDI32 KERNEL32 msvcrt USER32 WININET；Subsystem = Windows GUI
python3 tests/protocol_smoke.py    # 14 项全过
```

## 6. 已知限制（M1 边界，非缺陷）

- 消息以纯文本显示（服务器 HTML 剥标签后），BBCode 富文本渲染在 M3
- HTTPS 在 XP 上受旧 SChannel 限制，**目标场景是自托管/局域网 HTTP**，
  或服务端配兼容老 TLS 的网关——这是平台物理限制
- comctl32 v5 控件不支持主题化，视觉就是经典灰面板（预期行为）

## 7. 里程碑规划

- [x] **M1** 登录（验证码/错误原因）→ 房间窗 → 频道/成员/历史消息 →
      polling 实时收发 + 心跳 + 断线重连 + Load More
- [ ] **M2** 管理员操作（New/Remove/Rename/Promote Channel，按 `/api/me` 的 role 显隐）、
      BBCode 标签辅助（Style Tags 组合框包裹选中文字）
- [ ] **M3** BBCode → RichEdit 富文本（`[quote]` 黑底白字、`[ref=id]` 引用气泡）
- [ ] **M4** 附件（`/cache_upload` multipart、Show Attachments 管理、GDI 图片预览）、
      WAV 音效（join/leave/msg/send/file）
- [ ] **M5** 管理员删消息/删资源/踢人（DELETE 接口 + socket `mod_del`）、
      托盘图标、版本资源、**XP 真机验证**

## 8. 编码约定（延续现有代码）

- 文件头统一 `/* yacs-win32 -- xxx.c ... Released under the MIT License. */`
- 命名：`snake_case` 函数/变量；`yacs_` 前缀为 API 层、`sio_` 为协议层、
  `sb_`/`b64_`/`url_`/`str_`/`x` 前缀为 util
- 内存一律走 `xmalloc/xrealloc`（失败即弹窗退出）；堆所有权随消息转移
- 所有 Win32 调用用 A 后缀版本（ANSI），不启用 UNICODE
- 服务器地址/昵称/token 等用户输入存于 `g_creds`（`gui.h`），勿散落全局变量
- 产物视觉参照 `docs/room.png`（网页版 98.css 风格），但直接用原生控件呈现
