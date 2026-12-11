# OFD SDK 迁移记录（ABI 1 / v0.1.0 loong64）

## 文字行文方向（ABI 1 内新增）

`ofd_draw_object` 末尾新增 `double text_direction_degrees`：文字行文方向（页面坐标，
度）。`rotation_degrees` 仍是字形角度，两者在 `ReadDirection` 为 90/270 时相差 90°，
例如 Foxit 用 `CTM = rotate(-90)` + `ReadDirection="90"` 表示“行文向右、字形各转
−90°”的标签和标题。可编辑导入据此按字拆成多个文本对象：每个字按 `rotation_degrees`
旋转、沿 `text_direction_degrees` 排布，因此与阅读模式外观一致（见 `EDITOR.md`）。
只有一个字的对象不拆，直接按 `rotation_degrees` 旋转整个文本框。

同一处新增 `int32_t char_direction_degrees`（同样追加在结构体末尾）：OFD 的
`CharDirection`，阅读器把每个字绕自己的原点再转这个角度，行文方向不变。可编辑导入把它
加到字形角度上（`rotation_degrees + char_direction_degrees`），带该属性的文本对象不参与
相邻行文合并。`ReadDirection` 180/270 的行文方向按渲染器推进的方向取反，所以按
`text_direction_degrees` 排布的消费方拿到的是阅读顺序。

`bounds.x`/`baseline_mm` 是**第一个字自己的原点**，也就是逐字排布时第一笔的笔位：阅读器
把每个字画在原点“之前”（沿行文轴回退一个字宽），所以按 `Boundary` 前缘再往前一个字摆放
会让整行差一个字（`10页.ofd` 第 7 页的文字会压不上虚线下划线，拼音指南的小字也会错位）。
`f2cfd381` 起 visitor 上报该原点，不再上报前缘。

开发阶段 ABI 仍为 1：字段直接加在结构体末尾，`ofd_abi_version()` 与 `sd/inc/ofdsdk.hxx`
的 `ABI_VERSION` 都不变，但 SDK 与 LoongOffice 必须用同一次构建。

## 资产与版本

- 目标包：`debian/prebuilt/ofd-engine_0.1.0_loong64.deb`
- SHA-256：`30ffe0cc6f541ce8245e0a1731d7b4c47890b4da758a640d821bd1ea445ce091`
- 包内 `usr/include/ofd.h` 与 `external/ofd-sdk/include/ofd.h` 逐字节一致。
- `libofd.so.0` 导出本轮需要的 41 个 `ofd_*` 符号，包括
  `ofd_visit_page_objects_v10`、`ofd_visit_navigation`、`ofd_write_pdf_page`。
- `ofd_abi_version()` 返回 `1`。阅读和编辑都通过 `sd/inc/ofdsdk.hxx` 检查该值。

当前 SDK 由 `ofd-engine` 的 `loong64-sdk` 工作流构建，标签 `v0.1.0`；本轮预编译包已包含
`OFD_DRAW_TEXT` 的 `OFD_DRAW_BOLD`/`OFD_DRAW_ITALIC` 上报、实际字体家族名上报和旧
Symbol PUA 到 Unicode 的转换修复。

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
| 对象几何 | `x/y/width/height` 字段 | `bounds` | 全部改用 `object.bounds`；带 CTM 的图片例外，见下 |
| 裁剪 | `rectangular_clip`/`clips` | 同左 | 路径按 `ofdApplyClip()` 展开填充与描边；图片走 `ofdImageClip()` |
| 图片裁剪 | `PICTURE_CLIP` + `PICTURE_FILL` | 完整 PNG + `clips` | 无变换图片：矩形裁剪转 `SdrGrafCropItem`，非矩形裁剪转位图填充路径 |
| 图片缩放/矩阵 | `transformed_image`/`image_matrix` | 同左 | 见“带 CTM 的图片”一节 |
| 文字 | `OFD_DRAW_TEXT` + `source_text`，粗体/斜体 flags | `OFD_DRAW_TEXT`，`source_text` 同步文字，flags 为 `OFD_DRAW_FILL` 加 `OFD_DRAW_BOLD`/`OFD_DRAW_ITALIC`；`font_utf8` 为实际选中的家族名；旧 Symbol PUA 转为 Unicode | 文字分组/字距逻辑保留；字重和姿态写入字符属性，错切斜体用合成斜体近似；别名/回退字体与阅读器一致；公式符号不再 tofu |
| 字体 | `OFD_DRAW_FONT` 携带字体字节 | 不发送 | 嵌入字体不激活，使用系统字体；需 SDK 增加字体访问 |
| 对象/链接关联 | `BEGIN_OBJECT`/`END_OBJECT` + 链接 flags | 不发送 | 链接按页面区域建立透明热点；批注只保留元数据 |
| 链接动作 | `action_*` 字段 | 不发送 | 附件/声音/影片动作丢失；需 SDK 扩展链接字段 |
| 链接目标 | `destination_*`/`destination_zoom` | 仅 `OFD_LINK_URI`/`OFD_LINK_GOTO` + `target_page` + URI | 只保留内部页目标或外部 URI；fit 锚点细节丢失 |
| 目录 | flags bit0=书签、bit1+=深度、URI 在 `source_text` | `flags` = 深度，`bytes` = 标题，`target_page` | 更新 `collectOfdNavigation()`；外部目录 URI 和书签标记丢失 |
| 批注 | `bytes` 为批注文字 | 只发送类型/子类型/作者/时间/几何 | 批注文字为空；外观对象仍作为页面内容导入 |
| 混合模式 | `blend_source`/`blend_bytes` | 只发送 `blend_mode` | 保留 `ofd-blend-mode` 属性；无背景源时不再合成组 |

需要 SDK 修复的项：字体资源、错切斜体的精确 skew 角度（当前按合成斜体近似）、链接动作、
fit 目标、批注文字、目录外部 URI/书签。
在这些字段加入 ABI 前，不应把这些丢失项当作 LoongOffice 回归。

## 带 CTM 的图片

`image_matrix` 把图片的**单位正方形**映射到页面毫米（cairo 约定：`x' = xx*x + xy*y + x0`，
`y' = yx*x + yy*y + y0`），而 `bounds` 是 `Boundary` 盒经过同一矩阵的结果，因此对带 CTM 的
图片**不是绘制区域**。`rectangular_clip` 也是 `Boundary` 盒（与父裁剪相交），阅读器把它作为硬
裁剪套在对象上，所以旋转后的图片可能被它切掉一角。编辑导入因此以 `image_matrix` 为准：

- 绘制区 = `image_matrix` 作用在单位正方形上的平行四边形；
- 可见区 = 绘制区 ∩ `rectangular_clip` ∩ 每个 `clips` 元素（`ofdApplyClip()`）；
- 可见区为空（完全被裁掉）的对象直接跳过，页面转换继续。

可见区在图片自身坐标里是矩形时，保留图片对象：几何放在可见子矩形经过 `image_matrix` 的位置，
源图用 `SdrGrafCropItem` 裁到同一比例。两者都会把保留的源区域拉伸到自身几何，所以几何必须
收缩到可见部分，否则被裁掉的区域会被放大铺满整个对象。

可见区在图片坐标里不是矩形（例如旋转图片遇到三角形裁剪）时，Draw 无法用源图裁切表达，
改为“精确轮廓 + 位图填充”：

- 图片矩阵只含缩放/平移时，位图填充用按可见包围盒裁切的源图（与无 CTM 的既有行为一致）；
- 含旋转或错切时，用 `Bitmap::TransformBitmap()` 把仿射烘焙进页面空间的位图，再用它填充轮廓，
  因此外观与阅读器一致但该对象不再是图片对象。分辨率取源图密度、上限 300 dpi，光栅总量
  上限 4096×4096 像素。若烘焙失败则退回“图片对象 + 可见包围盒裁切”（近似，会显示包围盒内
  被裁掉的部分），并写 `sd.ofd` 的 `SAL_INFO` 日志。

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
