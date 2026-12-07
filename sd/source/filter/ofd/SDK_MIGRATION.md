# OFD SDK 迁移记录（ABI 1 / v0.1.0 loong64）

## 资产与版本

- 目标包：`debian/prebuilt/ofd-engine_0.1.0_loong64.deb`
- SHA-256：`cbbf6c6671ae7ba3f70993b14e430ac795d5fdb206734da30720f7d2b8c251a1`
- 包内 `usr/include/ofd.h` 与 `external/ofd-sdk/include/ofd.h` 逐字节一致。
- `libofd.so.0` 导出本轮需要的 41 个 `ofd_*` 符号，包括
  `ofd_visit_page_objects_v10`、`ofd_visit_navigation`、`ofd_write_pdf_page`。
- `ofd_abi_version()` 返回 `1`。阅读和编辑都通过 `sd/inc/ofdsdk.hxx` 检查该值。

`ofd-engine` 的 `v0.1.0` Git 标签本身仍是没有 visitor 的旧源码；私有 Release 中的
`v0.1.0` 资产已由 `main` 刷新（`2977aef Refresh the private v0.1.0 loong64 SDK from main`）。
因此本轮不需要重新发版，但不要把旧标签源码重新打成同名 SDK。若后续修改
`include/ofd.h` 的 ABI，需要发布新的 SDK 版本（不能继续复用 `v0.1.0` 文件名）。

与旧 `v0.1.0` 标签源码的差异：新增 `OFD_WARNING_DRAW_FLATTENED`、全部
`ofd_draw_object`/`ofd_draw_command`/`ofd_draw_clip`/`ofd_draw_stop` 定义、
`ofd_visit_page_objects_v10`、`ofd_visit_navigation`。这些正是本轮调用方使用的接口。

## 共用适配层

- `sd/inc/ofdsdk.hxx`：直接包含 SDK 的 `ofd.h`，用 `decltype(&::ofd_*)` 定义函数指针，
  定义 `ABI_VERSION = 1`，并提供可选 `ofd_status_string`。
- `sd/source/filter/ofd/ofdsdk.cxx`：进程内只加载一次 `libofd.so.0`，检查 ABI，解析
  必需符号；`ofd_write_pdf_page` 为可选符号，缺失时打印回退到栅格打印。
- 阅读路径 `sd/source/filter/pdf/sdoffilter.cxx` 与编辑路径
  `sd/source/filter/ofd/sdofdedit.cxx` 都只通过 `sd::ofd::api()` 访问引擎。
- 旧 `libloongofdedit.so.0`、`lo_ofd_edit_*`、`editable-renderer.patch`、
  `exports.map`、独立 CMake 构建和 Debian 打包入口已删除。

## ABI 1 visitor 与旧私有 visitor 的语义差异

新 visitor 实际只发送：路径、PNG、文字、组开始/结束、链接、批注。旧私有补丁还发送
字体、对象作用域、SVG、图片裁剪/填充、链接动作和 fit 目标。调用方已按实际输出调整：

| 能力 | 旧私有 visitor | ABI 1 | 迁移处理 |
|---|---|---|---|
| 对象几何 | `x/y/width/height` 字段 | `bounds` | 全部改用 `object.bounds` |
| 裁剪 | `rectangular_clip`/`clips` | 同左 | 路径继续按裁剪区域展开描边；图片新增 `ofdImageClip()` |
| 图片裁剪 | `PICTURE_CLIP` + `PICTURE_FILL` | 完整 PNG + `clips` | 矩形裁剪转 `SdrGrafCropItem`；非矩形裁剪转位图填充路径 |
| 图片缩放/矩阵 | `transformed_image`/`image_matrix` | 同左 | 保留 `TRSetBaseGeometry` |
| 文字 | `OFD_DRAW_TEXT` + `source_text`，粗体/斜体 flags | `OFD_DRAW_TEXT`，`source_text` 同步文字，flags 只有 `OFD_DRAW_FILL` | 文字分组/字距逻辑保留；粗体/斜体降级为常规字重 |
| 字体 | `OFD_DRAW_FONT` 携带字体字节 | 不发送 | 嵌入字体不激活，使用系统字体；需 SDK 增加字体访问 |
| 对象/链接关联 | `BEGIN_OBJECT`/`END_OBJECT` + 链接 flags | 不发送 | 链接按页面区域建立透明热点；批注只保留元数据 |
| 链接动作 | `action_*` 字段 | 不发送 | 附件/声音/影片动作丢失；需 SDK 扩展链接字段 |
| 链接目标 | `destination_*`/`destination_zoom` | 仅 `OFD_LINK_URI`/`OFD_LINK_GOTO` + `target_page` + URI | 只保留内部页目标或外部 URI；fit 锚点细节丢失 |
| 目录 | flags bit0=书签、bit1+=深度、URI 在 `source_text` | `flags` = 深度，`bytes` = 标题，`target_page` | 更新 `collectOfdNavigation()`；外部目录 URI 和书签标记丢失 |
| 批注 | `bytes` 为批注文字 | 只发送类型/子类型/作者/时间/几何 | 批注文字为空；外观对象仍作为页面内容导入 |
| 混合模式 | `blend_source`/`blend_bytes` | 只发送 `blend_mode` | 保留 `ofd-blend-mode` 属性；无背景源时不再合成组 |

需要 SDK 修复的项：字体资源、文字字重/斜体/skew、链接动作、fit 目标、批注文字、
目录外部 URI/书签。
在这些字段加入 ABI 前，不应把这些丢失项当作 LoongOffice 回归。

## 已验证行为

- Debian SDK 校验：`debian/scripts/check-ofd-sdk` 校验包 SHA-256、包内头文件与
  `external/ofd-sdk/include/ofd.h` 一致、目标架构 `libofd.so.0` 存在。
- 动态加载：`ofdsdk.cxx`、阅读路径、编辑路径均通过 `g++ -fsyntax-only`
  （使用 SDK 头文件和 LoongOffice 头文件）。
- 原生引擎（同版本 `main` 源码构建的 x86 库）样本探针：
  - `deferred-edit-links.ofd`：`abi=1`，4 页；链接 `kind=7`、
    `destkind=OFD_LINK_GOTO`、`target_page=1`、无命令/字节。
  - `10页.ofd`、`火车票.ofd`、`滴滴电子发票.ofd`、`为中华之崛起而读书.ofd`：只出现
    `kind=1/3/4`（路径/PNG/文字），没有 `kind=9/10/11/12/13`，确认旧分支代码路径
    不会被新 visitor 触发。
  - `ofd_visit_navigation()` 在现有样本上无目录项；导航代码已按 `flags=depth` 更新。
- Debian 脚本 `sh -n` 通过；`vendor-fetch-cache` 测试不再引用 OFD 源码仓库。

## 待验证项

- 在 loong64/目标 Release 环境完整编译并运行：
  - `draw_ofd_import` 阅读预览；
  - `draw_ofd_edit` 完整可编辑导入；
  - 阅读后点“编辑”的按页异步转换；
  - 打印/PDF 输出（优先 `ofd_write_pdf_page`，缺失时栅格回退）；
  - 编辑后 `draw_ofd_export` 导出 OFD；
  - `SdrOfdEditTest` 的链接锚点、回滚、保存屏障用例。
- 确认运行时 `ldd`/`/proc/<pid>/maps` 只加载
  `/opt/loongoffice/program/libofd.so.0`，不再出现 `libloongofdedit.so.0`。
- 用带目录、附件动作、批注文字、嵌入字体的样本确认上表差异的实际影响。
