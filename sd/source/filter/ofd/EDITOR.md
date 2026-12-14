# OFD 阅读模式的按需异步编辑

本文说明 `draw_ofd_import`（阅读）与 `draw_ofd_edit`（完整可编辑导入）共用的单页转换，以及阅读模式下点「编辑」后的按页异步转换、保存屏障和线程约束。基线提交 `9971d9566f2e`（OFD 矢量打印）。

## 入口与命令

| 场景 | 过滤器 | 代码 |
|---|---|---|
| 阅读（预览） | `draw_ofd_import` | `sd::ImportOfd`（`sd/source/filter/pdf/sdoffilter.cxx`）→ `sd::OfdFastDocument::Attach` |
| 完整可编辑导入 | `draw_ofd_edit` | `sd::ImportOfdForEditing`（`sd/source/filter/ofd/sdofdedit.cxx`） |
| 点「编辑」 | `SID_EDITDOC` | sfx2 清除 `ReadOnlyUI` 并广播 `ModeChanged`；`DrawViewShell::Notify` 调 `OfdFastDocument::SetEditMode(true)` 与 `RequestOfdPage()` |
| 保存 ODG | `draw8` | `DrawDocShell::Save/SaveAs` → `OfdFastDocument::PrepareForSave()` |

阅读模式只把文档设为 **UI 只读**（`SetReadOnlyUI`），与 PDF Fast 一致，因此原生「编辑」命令可用；不再写 `SID_LOCK_EDITDOC/LOCK_SAVE/LOCK_EXPORT` 或 `SetReadOnly()`。

`.ofd` 文件总是由原生 OFD 阅读/编辑过滤器处理：类型检测对 `.ofd` 固定选择 `ofd_NativeReading`，不依赖环境变量，也没有 `--enable/--disable-ofd-native` 开关（`filter/source/config/cache/typedetection.cxx`）。命令行转换因此不需要任何额外设置，无头运行时也不需要 `LOONGOFFICE_NATIVE_OFD`（该变量已删除）。

当前页取自 `SdrView::GetSdrPageView()->GetPage()`，与显示一致；`SwitchPage` 与 `ModeChanged` 都会重新请求。

## 单页转换的四段

1. **文档初始化**：页序、页尺寸、稳定页标识（`SdrPage::GetUniqueID()`）、阅读预览对象（`OfdPageObject`，每页一个）。
2. **单页数据准备（后台线程）**：`OfdEditSource::visitPageData()` 在 worker 线程调用公共 `ofd_visit_page_objects_v10()`，把 `ofd_draw_object` 深拷贝为 `OfdDrawRecord`/`OfdPageData`（引擎载荷只在回调期间有效）。图片裁剪区域由 `item.clips`、`rectangular_clip` 与带 CTM 时的 `image_matrix` 计算，不再依赖私有图片填充记录。产出与 Draw 模型完全解耦。
3. **单页对象创建（主线程，按时间预算分批）**：`OfdPageBuilder` 逐条记录调用 `importOfdObject`（文字、路径、PNG 图片、分组、裁剪、渐变、混合、链接/批注元数据），每批约 8 ms 后交还事件循环。ABI 1 不发送字体资源，`activateFonts()` 因此是兼容空实现；文字使用系统可用字体。对象先进入未挂接的临时 `SdrPage`，因此界面看不到半成品。
4. **提交（主线程，一次，可回滚）**：核对会话/页标识/页未被用户改动后，由 `applyOfdPageCommit()` 按「链接区域（暂存页）→ **页面快照** → 链接目标准备 → 主控页与尺寸 → 对象交换 → 点击动作 → 批注 → 文档属性」顺序执行，全部成功才算完成。ABI 1 的链接只有页内目标或外部 URI，没有嵌入动作和 fit 目标，因此动作资源分支不再产生新属性。快照必须在准备之前：链接指向本页时锚点会插进当前页，若先建锚点再快照，回滚会把它重新插回。点击动作必须放在交换之后：链接区域的 UNO shape 只在其属于活动页面时才存在。每一步都记入 `OfdPageCommit`：失败时先恢复 `ActionResourceNames`/`ActionCount`/`DestinationCount`（否则重试会引用已被回滚删除的属性名，或跳过锚点编号），再恢复预览对象与原始对象列表、还原页面尺寸/边框/主控页/版式、删除本次写入的 `OFD destination` 锚点、删除新增批注、移除新增用户属性，页面回到重试前状态（日志 `ofd-edit-rollback`）。提交不进入撤销栈，也不把文档标记为已修改。

预览替换是原子的，完成后通过 `Link<bool, void>` 通知界面（清除 `SetContentReadOnly`、更新状态栏、离开等待光标）。`STR_OFD_PREPARING`、`STR_OFD_PREPARE_FAILED` 提示进行中与失败重试。

## 调度与取消

- 请求队列按「当前页优先」入队，同页重复请求合并；队列最多保留 2 项，丢弃的页在再次成为当前页时重新请求。
- 后台一次只解析一页：OFD 文档句柄只由 worker 线程使用。切页时正在解析的页会继续完成并进入解析缓存（最多 3 页 / 96 MiB），避免来回切页重复解析。
- 已经解析出数据的当前页会中断其它页的建模会话（时间预算内的批次），当前页立即开始构建。
- 解析缓存、界面事件与建模会话都由文档持有：关闭文档/销毁最后一个视图时停止并 join worker、移除排队 UI 事件、丢弃待投递结果。
- 提交前核对：文档会话仍有效、目标页存在且 `GetUniqueID()` 一致、页面仍只含预览对象（以及跨页链接写入的 `OFD destination` 锚点）。任何一项失败都保留预览并进入 `Failed`，重新请求该页即重试。
- 提交失败（链接属性异常、文档属性写入失败、注入故障等）同样回到预览状态，不残留半成品对象或属性；`OfdFastDocument::FailNextConversionForTest()` 提供确定性故障注入，`testFailedConversionRollsBackAndRetries` 覆盖 Failed→Preparing→Ready，`testLinkAnchorRollbackAndRetry` 用带跨页链接的样本（`sd/qa/unit/data/ofd/deferred-edit-links.ofd`）验证目标页锚点被删除且重试后锚点编号不变（`OFD destination 1`）；`testSelfLinkAnchorRollbackAndRetry` 用自引用链接样本（`sd/qa/unit/data/ofd/deferred-edit-self.ofd`）验证回滚后当前页只剩预览、没有残留锚点，重试后只有一个锚点且 `Bookmark` 指向它。

## 保存屏障

`PrepareForSave()` 在写目标文件之前完成所有未转换页：

1. 按**当前 Draw 页序**遍历（`PrepareForExport()`）：只物化仍存在于文档中的预览页；用户新增的页没有 OFD 内容，保持原样；被删除的页直接消失。页数不再要求与导入时一致。
2. 逐页 `waitForPage()`（后台解析，前台用 `SfxProgress` + `Reschedule()` 驱动进度、保持响应），随后整页同步建模并提交。
3. 最后写入或更新 `LoongOffice OFD Navigation` 文档属性，并用稳定页标识解析跨页目标的锚点。

稳定的页身份是唯一的绑定：`OfdFastDocument::Impl` 按导入的 OFD 页索引保存 `SdrPage::GetUniqueID()`，之后每次定位都按该标识在当前文档里查找（`pageById()` / `pageOf()` / `stateOf()`），不再假设「OFD 第 k 页 = Draw 第 k 页」。因此增页、删页、移动页之后预览仍与自己的页面对应，整页提交也不会把内容写到占用了旧位置的另一页上；`GetPendingPageCount()`/`HasPendingPages()` 只统计仍存在的预览页，删掉的预览页不参与保存确认和进度。

跨页链接与目录跳转：

- 目标页仍存在时按页标识解析，锚点属于目标页对象，页移动后一起移动，`Bookmark`/`target` 仍然有效。
- 目标页被删除时解析返回空：不再生成锚点（链接区域保留但不再带跳转；目录项保留标题但没有 `target`），因此不会误指到占用了旧位置的另一页。只有被重排时按名字仍能解析，跳转跟着原页走。已经转换过的源页在保存时也会被清理：`clearDanglingOfdLinks()` 在写文件前重新解析导入器写下的跨页动作，目标页不在时清空跳转（链接区域和对象本身保留），因此保存的 ODG 里不会留下指向已删除页的动作。
- 清理只针对 OFD 导入器自己的动作：`OfdImportContext::ImportedLinkActions` 按对象记录导入时写入的 `ClickAction` 与 `Bookmark`，只有仍在文档里、且当前动作仍等于该记录的对象才会被清理。用户自建的书签、以及在导入对象上重新设置过的跳转都不会被清掉——`BOOKMARK` 动作本身、无法解析的目标名、对象名前缀都不能证明动作来自导入器。单页提交失败时这些记录随 `OfdPageCommit::rollback()` 一起撤销。
- 模型里的跳转动作保存**裸名字**（`OFD destination N`）：`DrawDocShell::GotoBookmark()` 直接按页名/对象名解析，幻灯片放映也按名字比较，而 `SID_NAVIGATOR_OBJECT` 等派发器自己会补 `#` 组成跳转 URL。ODG 写出时由 `xmloff/source/draw/shapeexport.cxx` 把它变成**同文档片段**：`#` + URI 转义后的目标名（例如 `#OFD%20destination%201`，`tools/urlobj.hxx` 的 `INetURLObject::encode(..., PART_URIC, EncodeMechanism::All)`）。裸名字写进 `draw:a` 的 `xlink:href` 会被当成相对文档路径，重开后读成 DOCUMENT 动作，点击时走 `SID_OPENDOC` 去打开一个叫这个名字的文件（实测提示 “cannot be passed to an external application”），并不会跳页。
- 重开后的点击路径：Draw 的形状链接由 `SdrView` 的 UrlField 命中交给 `FuSelection`，由它用 `SID_FILE_NAME` 执行 `SID_OPENDOC`；`SfxApplication` 对以 `#` 开头的文件名走 `JumpToMark()` → `SID_JUMPTOMARK` → 解码片段名 → `DrawDocShell::GotoBookmark()` 跳页。因此 ODG 只需保证片段形式，重开后不需要 OFD 会话参与。注意 `FuExecuteInteraction`（`OnClick` 动作）对 `GraphicDocShell` 直接返回，Draw 里真正可点的路径是形状超链接。
- 保存是幂等的：`LoongOffice OFD Navigation` 已存在时改用 `setPropertyValue` 更新而不是再次 `addProperty`（否则第二次保存抛 `PropertyExistException`）；目录锚点按目标页复用（`Impl::NavigationAnchors`），第二次保存不叠加隐藏的 `OFD destination` 对象，也不重新编号。

复制页的语义：复制预览页（`DuplicatePage`/`.uno:DuplicatePage`）产生的是普通 Draw 页——页标识（`SdrPage::GetUniqueID()`）是新的，预览对象仍指向原来的 OFD 页。它按需注册成独立的转换状态（`Impl::stateOf()`），因此保存/导出时会从同一 OFD 页各自转换，原页和复制页互不影响。导航身份只属于导入时的那一页：锚点写在 `Sources[index].TargetId` 对应的页上，跨页链接和目录目标也按该页标识解析，所以复制页不会抢占原页的导航/链接目标（已有锚点留在原页，跳转不会落到紧跟其后的复制页）。也因此，在同一会话里转换复制页会把它自己的 OFD 页链接再导入一次（目标页上会多一个指向同一页的锚点）；副本的内容按原页 OFD 内容生成，之后对副本的编辑就是普通 Draw 编辑，与原页无关。

锚点不会被复制：`SdDrawDocument::DuplicatePage()`（页面面板/幻灯片排序器/`SID_DUPLICATE_PAGE`）和 `SdXImpressDocument::InsertSdPage(..., bDuplicate)`（`XDrawPageDuplicator`）在克隆标准页后调用 `sd::RemoveOfdDestinationAnchors()`，把副本继承来的 `OFD destination …` 对象删掉。书签按对象名在全文档里查找并取第一个匹配项（`SdDrawDocument::GetObj()`），所以如果副本带着同名锚点并且排在原页前面（或原页被删掉），已有的跨页链接就会跳到副本；删掉副本上的锚点后，链接目标只会落在导入时那一页上。

保存被取消（GUI 下确认框回答「否」）或任一页转换失败时返回 `false`：目标文件保持原样，编辑会话与已完成的转换、用户编辑、撤销历史都保留，可再次保存重试。单页失败仍按上面的提交事务回滚到预览（`ofd-edit-rollback`），下一次保存或该页请求即重试；已全部转换的会话再次保存只重写导航属性，不重新转换任何页。转换本身不产生撤销项，也不改变「已修改」状态。

注意语义边界：屏障在写文件之前就把当前文档的页面物化为 Draw 对象。若之后 ODG 写出本身失败，目标文件不受影响，但本次会话已经是「全部转换完成」的状态——这是有意的取舍，避免写出半成品 ODG；需要严格事务语义时应改为先写临时文档模型。

## 可编辑导入与文字方向

`importOfdText()` 用 `text_direction_degrees` 作为文本框的旋转角。当它与
`rotation_degrees`（字形角度）不一致时（`ReadDirection` 为 90/270，Foxit 用它表示
“行文向右、字形各转 −90°”的文字），整段文字按**每个字一个文本对象**导入：每个对象用
字形角度旋转、沿行文方向按文字步进排布，外观与阅读模式一致。Draw 的文本对象只能整体
旋转，无法只转字符，因此这是唯一能同时保持可编辑和外观一致的表示；代价是这类行文在
“导航”里会看到较多小文本框。

只有一个字的文本对象不拆：单字没有“行文方向”可言（它的行文轴就是矩阵的 local y），
上述两个角度必然相差 90°，直接按字形角度旋转整个文本框即可。Foxit 把旋转行的标点、
以及 `10页.ofd` 带圈字符里的每个字、作者行的“唐”、`0 行` 的“行”都写成这样的独立单字
对象；早先只对多字行文拆分，这些单字因此按行文方向（页面横向）摆放而正面朝上，与阅读
模式里“平躺、字头朝左”的字形不符。

字形角度是**矩阵角度加 `CharDirection`**：阅读器把每个字绕自己的原点再转
`char_direction_degrees`（ABI 1 里新增的字段，见 `SDK_MIGRATION.md`），行文方向不受影响
（字在原地转）。因此拆字时每个对象按 `rotation_degrees + char_direction_degrees` 旋转，
单字同理；带 `CharDirection` 的文本对象也不参与相邻行文合并（`appendText()` 立即输出），
否则一个 Draw 文本框无法表达逐字旋转。

文本框的原点是**第一个字的字原点**（`bounds.x`/`baseline_mm`），逐字排布时笔从这里出发：引擎保证这一点，包括 Foxit 那种“字形挂在原点之前”的竖直行文——此时 `bounds.x` 仍是第一个字的原点，而不是 `Boundary` 前缘再往前一个字的位置。按前缘摆放会让整行沿行文方向差一个字，表现为文字压不上自己那排虚线下划线、拼音指南里的小字与所属汉字错位（第七页那类内容）。

注意 OFD 的角度按屏幕顺时针计，Draw 的 `NbcRotate` 正角为逆时针，所以传参取负。

文字的 `font_utf8` 是渲染器实际选中的 FreeType 字面家族名，而不是 OFD 请求的
`FamilyName`。因此 `KaiTi_GB2312`、`FangSong_GB2312` 等旧名会变成 `KaiTi` 或 Fontconfig
选出的替代家族（如 `Noto Sans CJK SC`），`Calibri`/`Arial` 也会变成 `Carlito`/`Liberation
Sans`；编辑模式与阅读模式因此使用同一张字面。这是旧私有 visitor 的语义，本轮已恢复。

旧 Symbol 字体（`Symbol`/`SymbolMT` 等）的文字用 Microsoft Symbol PUA（`F020`–`F0FF`）
编码。visitor 现在按渲染器的 `symbol_unicode()` 映射把文字转成 Unicode（`F03D` → `=`、
`F062` → `β`、`F0B6` → `∂`、`F0CF` → `∉`），因此公式里的 `= + − ∂ β ∈ ∉ [ ]` 等符号
在编辑模式不会再变成方框/tofu；这覆盖 `10页.ofd` 第 10 页的“公式”示例。

## 阅读瓦片与超采样

阅读模式的页面由 `OfdSource` 在后台线程按 512×512 设备像素的瓦片调用 `ofd_render_region()` 生成，瓦片以外的那层整页缩略图（512 px 长边）用于首屏，平板/导出等无视口场景只保留缩略图。

瓦片可以按 `LO_OFD_TILE_SUPERSAMPLE` 指定的倍数（1–4，默认 **2**）**超采样**：引擎按 N 倍设备分辨率绘制，再用 N×N 盒式滤波缩回，并在缩回时对细暗笔画做对比度保持。这样做的原因是引擎对描边有「最少 1 个设备像素」的下限——直接按设备分辨率绘制时，细线（例如 Foxit 把空心文字存成的 0.085 mm 路径描边）和最小字号字形每个都占满一个像素，低缩放下会显得发黑、空心字看起来像实心；超采样后这个下限只相当于 1/N 个设备像素，笔画与字形恢复平滑。普通的 N×N 平均会把只剩 1/N 像素宽的黑线平均成浅灰，因此 `downsample()` 会在「浅色底上的细暗特征」块里把结果向最暗样本拉近，同时保持照片和实心区域不变。

- `1` 或 `0`：关闭，渲染成本最低，与 PDF 阅读器的笔画粗细最接近。
- `2`（默认）：低缩放观感接近 `ofd-demo`（该工具在 ≤100% 缩放时固定 4× 超采样），细线对比度比纯平均更接近 PDF。
- `3`/`4`：更平滑，渲染时间按平方增长。

只在页面小于约 200 dpi 时启用（`pixelWidth / 页面毫米宽 × 25.4`），更高缩放时描边本来就宽于一个设备像素，再加采样只是浪费。缩略图与打印瓦片（`printTile()`，走矢量 PDF 打印路径时不用）固定为 1×；`Key` 里带上倍数，避免同一位置缓存到不同质量的瓦片。盒式滤波与细线对比度保持在后台线程完成（`OfdSource::downsample()`，纯 `uint32_t` 运算，不碰 VCL），UI 线程仍只做限量的 `Bitmap` 转换。

## 打印与导出

未转换页仍是单个 `OfdPageObject`：`sd::IsNativeOfdPage()` 允许该类页面上额外的 `OFD destination` 锚点（跨页链接写入目标页），因此阅读模式与仅转换了部分页面的会话仍走矢量 OFD 打印/PDF 导出路径。已转换页按普通 Draw 对象输出。

导出 OFD（`draw_ofd_export`）时不再使用预览页：过滤器在 `getRendererCount()` 里带 `MaterializeDeferredPages = true`，`SdXImpressDocument` 据此调用 `OfdFastDocument::PrepareForExport()`，先按当前页序逐页 `waitForPage()` + 整页建模，再分页导出，因此已修改页与未修改页都会按当前 Draw 内容完整输出。`PrepareForExport()` 与保存屏障 `PrepareForSave()` 共用同一段物化代码，区别只是不写 `LoongOffice OFD Navigation` 文档属性；两者都接受增删页和重排后的页数。物化失败时抛 `RuntimeException`，导出不生成目标文件。详见 `filter/source/ofd/README.md`。

PDF 导出（`draw_pdf_Export`）把原生 OFD 页作为单页 PDF 嵌入成 Form XObject。嵌入层原样复制源页的内容流、字体资源和 ToUnicode 流（`PDFObjectCopier`），所以引擎写出的可选文字在最终 PDF 里仍是文字；`validation/run-ofd-pdf-text.sh` 逐页对比最终 PDF 与引擎单页 PDF 的文字，确认嵌入不丢字、不重复、不改顺序。引擎侧的取舍（哪些文字保持轮廓）见 ofd-engine 的 `docs/architecture.md`。

## 线程与生命周期约束

- 后台：OFD 解析、SVG/PNG 栅格化、裁剪几何计算、字体文件字节。不调用 UNO/VCL 模型。
- 主线程：对象创建、`VirtualDevice` 文字度量、UNO 属性、文档属性、页面挂接、通知。
- `OfdPageBuilder` 引用临时页与元数据，成员声明顺序保证先析构 builder 再析构临时页。
- worker 线程创建、使用、关闭自己的 `OfdEditSource`；`OfdEditSource::open()` 读取全部页尺寸（与阅读器各自的句柄，互不共享）。

## 已知缺口

- ABI 1 不发送 `OFD_DRAW_FONT`，嵌入字体不会安装到 Draw；文字回退到系统字体，字形度量可能与 OFD 内嵌字体不同。需要 SDK 增加字体资源访问接口。
- ABI 1 不发送 `OFD_DRAW_BEGIN_OBJECT`/`END_OBJECT`，链接和批注不再与具体对象分组；链接按页面区域建立透明热点，批注只保留作者、时间、类型和几何。
- ABI 1 不发送链接的 `action_type`/`action_bytes`/`action_extension`/`action_operator`/`action_volume`/`action_repeat`，也不发送 `destination_type` 的 fit 细节和 `destination_zoom`。附件/声音/影片动作、XYZ/FitR/FitH/FitV 目标位置会丢失，只保留内部页目标或外部 URI。需要 SDK 扩展 `ofd_draw_object` 的链接字段。
- ABI 1 不发送 `OFD_DRAW_PICTURE_CLIP`/`PICTURE_FILL`，新 visitor 改为完整 PNG + `clips`。无变换图片：矩形裁剪转成图片源裁剪，非矩形裁剪转成位图填充路径。带 CTM 的图片以 `image_matrix` 为准（`bounds` 只是 `Boundary` 盒，不是绘制区域）：可见区在图片坐标里是矩形时保留图片对象并做源图裁切；不是矩形时（如旋转图片 + 三角形裁剪）降级为「精确轮廓 + 烘焙位图」，此时该对象不再是图片对象，像素按源图密度重采样（上限 300 dpi / 4096²），详见 `SDK_MIGRATION.md`。
- 路径的 `<Clips>` 列表与 `rectangular_clip` 走同一个 `ofdApplyClip()`：填充与描边都展开成裁剪后的面积形状，因此带裁剪的虚线描边失去可编辑的虚线样式，只保留外观。ABI 1 总是把对象边界作为 `rectangular_clip` 上报，所以这个分支实际上一直生效；`clip_count` 现在也单独触发它，避免将来 SDK 只发裁剪列表时静默跳过裁剪，`tryOfdShapedText()` 同样拒绝带裁剪的路径。
- ABI 1 的 `OFD_DRAW_TEXT` 现在上报 `OFD_DRAW_BOLD`/`OFD_DRAW_ITALIC`：字体的 `Bold`/`Weight`、`Italic`，以及用 `Fill`+细描边模拟的粗体和用错切 CTM 模拟的斜体都会带上对应标志。导入把这些标志写入字符字重和姿态；错切斜体没有独立的角度字段，由 VCL 的合成斜体绘制（约 1/3，与该样本 CTM 的 0.342 基本一致）。需要逐字精确斜切角度时仍需 SDK 增加 skew 字段。
- ABI 1 不发送 `source_text` 的图形文字回退，`tryOfdShapedText()` 只对将来带该字段的路径生效。
- 阅读模式的原生 GUI 打开在本机 WSL 环境会停在错误对话框（关闭 `OfdFastDocument::Attach` 的基线分支同样卡住），因此点「编辑」、保存确认框、真实 `Ctrl+P` 仍需在可用 GUI 或目标平台上验收。

## 本地测量入口

- `make CppunitTest_sd_ofd_edit_test`：功能覆盖（当前页优先、重复请求合并、切页保留编辑、保存屏障、重开校验、转换中销毁文档、提交失败回滚与重试、裁剪形状保持阅读器可见区域、全部转换后增删页与重排保存、部分转换时重排并删除预览页、复制预览页后的转换与导航身份、复制带锚点的目标页并验证重开后的跳转（`testDuplicatedTargetPageKeepsTheOriginalLinkTarget`）、删除目标页后清除失效跳转且保留用户书签（`testDeletedTargetPageDropsTheLinkAction`）、删除原页只留副本时同样清除（`testDeletedTargetPageWithACopyDropsTheLinkAction`）、用户在导入链接上重设跳转不被清理（`testRetargetedImportedLinkKeepsTheUserJump`）、带目录样本的首次另存与再次保存、页结构变化后的 OFD 导出）。裁剪回归样本 `sd/qa/unit/data/ofd/clip-shapes.ofd` 由 `validation/make-ofd-clip-sample.py` 生成（固定时间戳，可重复生成）。目录样本 `sd/qa/unit/data/ofd/deferred-edit-nav.ofd` 由 `validation/make-ofd-nav-sample.py` 从 `deferred-edit.ofd` 注入 `<ofd:Outlines>` 生成：四个条目（Cover/Chapter 1/Section 1.1/Appendix，深度 0/0/1/0，目标页 1/2/3/4），ABI 1 的 `ofd_visit_navigation` 能读出这四项，因此首次另存会写入导航属性，第二次保存会命中「属性已存在」的路径。
- `LO_OFD_PERF_FILE=/path/x.ofd LO_OFD_PERF_PAGE=9 SAL_LOG="+INFO.sd.ofd" make CppunitTest_sd_ofd_edit_test CPPUNIT_TEST_NAME=testConversionTiming`：打印 `ofd timing:` 并输出 `ofd-edit-parse`/`ofd-edit-batch`/`ofd-edit-ready` 计时。
- `testRotatedTextKeepsTheGlyphAngle`：转换 `sd/qa/unit/data/ofd/rotated-text.ofd`（由 `validation/make-ofd-rotated-sample.py` 生成，固定时间戳可重复生成）后检查页面里每个文字对象的旋转角（归一化到 0…180°）：`AB` 为 0，旋转行的单字“，”/“行”、`CharDirection="90"` 的单字“唐”和两字的“带圈”都是 90°（9000）。单字对象按行文方向摆放（0°）会让这个用例失败。
- `validation/` 下的脚本：同步/异步 ODG 等价比较、整文件耗时对比、驱动原生 UI 的 UNO 验收脚本，以及 `make-ofd-rotated-sample.py`、`make-ofd-link-sample.py`（在四页样本上注入 `Goto/Dest` 链接，`links` 为跨页、`self` 为自引用；`attachment` 变体尚未跑通，见下）和 `make-ofd-clip-sample.py`（生成 `clip-shapes.ofd`：只有 `<Clips>` 的路径、矩形/非矩形裁剪、带 CTM 的矩形与非矩形裁剪、完全裁掉的对象）。
- `validation/run-ofd-pdf-text.sh <source.ofd> <work-dir>`：`draw_pdf_Export` 的文字层验收。`TREE`/`PROGRAM` 指向被验收的构建，`OFD_ENGINE` 指向构建所用的 libofd.so，`PAGES` 选页（默认 `1`，可写 `1,250,500`、`first,last`、`1-500` 或 `all`）。检查器 `check-ofd-pdf-text.py` 递归进入 Form XObject，要求带文字的页在 XObject 里有字体与 ToUnicode（排除回退成位图），并把每页文字与引擎同一页的单页 PDF 逐字对比；引擎侧再把那份 PDF 与 OFD 原文逐字对比（ofd-engine 的 `ofd-pdf-text`）。
