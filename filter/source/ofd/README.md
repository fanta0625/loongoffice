# 原生 OFD 导出

本文说明 LoongOffice 的 OFD 导出链路：分页接口、绘制操作到 OFD 图元的映射、包写入与交付语义、已知限制和验证入口。Draw、Writer、Impress 与 Calc 已接入，分页与写入部分与模块无关；字体嵌入留待后续阶段。

## 入口

| 场景 | 过滤器 | 代码 |
|---|---|---|
| Draw 导出（GUI 文件 → 导出、命令行） | `draw_ofd_export` | `filter/source/ofd/ofdexport.cxx`，服务 `com.sun.star.document.OFDFilter` |
| Writer 导出（GUI 文件 → 导出、命令行） | `writer_ofd_export` | 同上；文档服务 `com.sun.star.text.TextDocument` |
| Impress 导出（GUI 文件 → 导出、命令行） | `impress_ofd_export` | 同上；文档服务 `com.sun.star.presentation.PresentationDocument` |
| Calc 导出（GUI 文件 → 导出、命令行） | `calc_ofd_export` | 同上；文档服务 `com.sun.star.sheet.SpreadsheetDocument` |
| 绘制操作映射 | — | `filter/source/ofd/metafilemapper.cxx` |
| 包写入（OFD.xml、文档/页面 XML、资源） | — | `filter/source/ofd/ofdpackage.cxx`，接口 `include/filter/ofd/OfdPackage.hxx` |
| 预览页物化 | — | `sd::OfdFastDocument::PrepareForExport()`（`sd/source/filter/ofd/sdofdedit.cxx`） |

过滤器在 `filter/source/config/fragments/filters/` 下按模块注册，两者共用同一个服务：

| 文件 | 过滤器 | DocumentService |
|---|---|---|
| `draw_ofd_export.xcu` | `draw_ofd_export` | `com.sun.star.drawing.DrawingDocument` |
| `writer_ofd_export.xcu` | `writer_ofd_export` | `com.sun.star.text.TextDocument` |
| `impress_ofd_export.xcu` | `impress_ofd_export` | `com.sun.star.presentation.PresentationDocument` |
| `calc_ofd_export.xcu` | `calc_ofd_export` | `com.sun.star.sheet.SpreadsheetDocument` |

四者的注册属性相同：

- Type：`ofd_NativeReading`（与 OFD 类型关联，扩展名 `.ofd`，不新增类型以免影响类型探测）
- Flags：`EXPORT ALIEN 3RDPARTYFILTER`（`3RDPARTYFILTER` 即 `SfxFilterFlags::STARONEFILTER`，`SfxObjectShell::SaveTo_Impl` 因此走 `ExportTo` 调用本过滤器）
- UIName：`OFD - Open Fixed-layout Document (LoongOffice)`
- FilterService：`com.sun.star.document.OFDFilter`（模块由 `DocumentService` 与 `XRenderable` 决定，过滤器实现本身不分模块）

命令行：

```sh
soffice --headless --convert-to 'ofd:draw_ofd_export'    --outdir out doc.odg
soffice --headless --convert-to 'ofd:writer_ofd_export'  --outdir out doc.odt
soffice --headless --convert-to 'ofd:impress_ofd_export' --outdir out doc.odp
soffice --headless --convert-to 'ofd:calc_ofd_export'    --outdir out doc.ods
```

GUI 有两个入口，都走上面同一个过滤器：

- 「文件 → 导出」（`.uno:ExportTo`）：列表里出现上面 UIName 的条目，用户可再选别的格式。
- 「文件 → 导出为 → 导出为 OFD…」（`.uno:ExportToOFD`，Windows/Linux 菜单位置在 PDF 项之后）：不再询问格式，保存对话框直接预选 OFD（`.ofd` 扩展名、自动补扩展名、覆盖确认、取消都沿用现有对话框），命令按当前文档服务选过滤器：Writer→`writer_ofd_export`、Calc→`calc_ofd_export`、Impress→`impress_ofd_export`、Draw→`draw_ofd_export`。

`.uno:ExportToOFD` 的接线：`SfxVoidItem ExportToOFD SID_EXPORTDOCASOFD`（`sfx2/sdi/sfx.sdi`）、`SfxObjectShell` 槽（`sfx2/sdi/docslots.sdi`）、`SfxObjectShell::ExecFile_Impl`/`GetState_Impl`，以及保存对话框一侧的 `OFDEXPORT_REQUESTED` 模式（`sfx2/source/doc/guisaveas.cxx`：按 `Type=ofd_NativeReading` + 当前 `DocumentService` 选过滤器，`FILESAVE_AUTOEXTENSION` + `ofd` 扩展名）。`GetState_Impl` 用 `sfx2::HasOfdExportFilter()` 判断该文档类型是否有 OFD 导出过滤器，没有（例如 Writer/Web 文档）时命令不可用。标签在 `officecfg/.../UI/GenericCommands.xcu`：英文 `Export as ~OFD...`、中文 `导出为 OFD…`。

`validation/check-export-filters.py` 会把 `DrawingDocument` 的导出过滤器打印出来用于核对；Writer 与 Impress 的同一列表由 `validation/ofd-uno-acceptance.py` 打印，Calc 的由 `validation/calc-ofd-acceptance.py` 打印（`FilterFactory` 的 `EXPORT` 项即导出对话框的数据来源）。

## 分页与绘制操作

与 `filter/source/pdf/pdfexport.cxx` 相同的 `com.sun.star.view.XRenderable` 链路：

1. `RenderDevice` 从一开始就在渲染选项里：Writer 用它准备分页布局，sd 用它物化按需转换的 OFD 阅读页。
2. `getRendererCount()` 取页数（每页一个 renderer）。
3. `getRenderer(i)` 取该页的 `PageSize`（1/100 mm）。sd 返回**该页自身**的纸张尺寸，Writer 返回 `SwViewShell::GetPageSize()`，因此混合纸张尺寸/横竖混排的文档逐页正确。
4. 在同一个 `VirtualDevice` 上 `GDIMetaFile::Record()` 后再 `render(i)`。模块实际绘制到该设备，`VclMetafileProcessor2D` 把 drawinglayer 图元记录为 VCL metafile 动作，单位跟随模块设置的 `MapUnit::Map100thMM`（Writer 走 `SwViewShell::InitPrt()`，单位是 twip，映射器按 metafile 里的 `MAPMODE` 动作换算）。
5. 逐页把 metafile 动作映射为 OFD 对象，交给 `filter::ofd::Package`。

调用方给了 `PageRange` 时，谁选页取决于模块：Calc 在 `FillRenderMarkData()` 里自己按范围分页（过滤器不再二次筛选，否则会丢掉模块已经选好的页）；Writer 的分页不读这个选项（PDF 导出也是自己按范围取页），所以过滤器按同一套 1 起页号枚举出要渲染的 renderer 列表，并拿这个“输出页序号”而不是 renderer 下标去读模块记录的导航数据（见「PDF 导出数据的接线」）。

除 `RenderDevice` 外，渲染选项按模块补齐，通用映射仍留在共享后端：

| 选项 | 值 | 原因 |
|---|---|---|
| `MaterializeDeferredPages` | `true` | sd 的 OFD 阅读会话只持有预览页，导出前需物化（`OfdFastDocument::PrepareForExport()`） |
| `IsFirstPage` / `IsLastPage` | 逐页设置 | 与 PDF 导出相同：Writer 在第一页准备文档、在最后一页释放临时视图状态 |
| `IsSkipEmptyPages` | `false` | Writer 会为左右页样式插入空白页，跳过会改变页序；这与 PDF 导出的默认值一致 |
| `PerPageSize` | `true` | 让 sd 的 `getRenderer()` 报告**该页自身**的纸张尺寸（OFD 的 `PhysicalBox`）。sd 默认报告整份文档的打印区域（`VisArea(MSOLE_DOCPRINT)`），PDF 导出一直用这个值作页面尺寸，改成逐页会改变既有 PDF 输出（`testPdfFastUnchangedPageExport` 的 tagged/untagged 像素对比会失败），所以逐页尺寸必须显式请求 |
| `ExportHiddenSlides` | 由 FilterData 决定 | 演示文稿的隐藏页是否绘制（`render()` 默认跳过 `IsExcluded` 的页） |
| `ExportNotesPages` | 由 FilterData 决定，缺省 `false` | 演示文稿的备注页集合（见「演示文稿的备注页」）。sd 按它选择 `PageKind::Standard` / `PageKind::Notes` 的页数、纸张与绘制内容；非演示文稿的模块不读这个选项 |

因此任何实现了 `XRenderable` 的模块都能复用这条链路（Impress 接入只需注册过滤器条目，见下节）。

### FilterData 选项

调用方通过 `FilterData` 传这些选项（`XStorable::storeToURL()` 或 `--convert-to ofd:...:{...}`）。
命令行没有带类型的 `FilterData`，它把同一组选项作为一段 JSON 文本放在 `FilterOptions` 里（与
`filter/source/pdf/pdffilter.cxx` 相同），过滤器在没有 `FilterData` 时解析它；两者都给时以 `FilterData` 为准。

| 选项 | 默认 | 作用 |
|---|---|---|
| `ExportHiddenSlides` | `false` | 演示文稿的隐藏幻灯片（`SdPage::IsExcluded()`）是否进入输出。默认与 Impress 的 PDF 导出一致：隐藏页**不渲染也不写出**，页序因此从可见页重排。设为 `true` 时隐藏页按原位置输出，并把同名渲染选项传给 `render()`。 |
| `Selection` | 文档本身 | 传给分页器的选择对象，与 PDF 导出的同名 FilterData 相同。Calc 用它导出单元格区域、单张表或隐藏表；缺省是整份文档。 |
| `PrintContent` | 不传（= `0`） | `0` 全部工作表、`1` 选中的工作表、`2` 选中的单元格（与打印对话框的“打印内容”下拉框一致，Calc 在 `FillRenderMarkData()` 里读）。`2` 需要同时给 `Selection`；`1` 需要 `View`（见下），否则按全部工作表导出。 |
| `IsOnlySelectedSheets` | 不传（= `false`） | 只打印选中的工作表（`PrintContent=1` 的旧写法）；同样需要 `View`。`PrintContent` 优先。 |
| `PrintRange` | 不传（= `0`） | 打印对话框“打印范围”的单选：`0` 全部页、`1` 指定页。缺省 `0`。 |
| `PageRange` | 不传（= 全部页） | “页”编辑框的内容，如 `2-3`、`1,3-5`，1 起的页号。Calc 用它作为跨工作表连续编号的物理页号；给了 `PageRange` 而没给 `PrintRange` 时，过滤器自己补 `PrintRange=1`，否则 Calc 会忽略页范围（见下）。**Writer** 的分页不读它（PDF 导出也是自己按页范围取页），所以过滤器按同一套页号（1 起、与 PDF 导出相同）在本层选页：只渲染并写出范围内的页，`IsFirstPage`/`IsLastPage` 按输出页而不是文档页标记；范围选不到任何页时以 `page-count` 阶段失败。 |
| `EvenOdd` | 不传（= `0`） | `0` 不分奇偶、`1` 只打奇数页、`2` 只打偶数页。与页范围同时给出时 Calc 只按奇偶取页（打印对话框同样如此）。 |
| `SinglePageSheets` | 不传（= `false`） | 每张表一张页：`getRendererCount()` 返回工作表数，页尺寸是该表打印区域的大小，页眉页脚不打印。隐藏工作表也**会**被打印（与 PDF 导出相同）。 |
| `IsSuppressEmptyPages` | 不传（= `true`） | 是否跳过完全空白的打印页（`SkipEmpty`）。 |
| `View` | 不传 | 打印视图的控制器（`frame::XController`），`PrintContent=1` / `IsOnlySelectedSheets` 从这里读“选中的工作表”（`XSelectedSheetsSupplier`）。命令行/转换没有视图，需要这两种打印内容时由调用方传入当前控制器。 |
| `ExportNotesPages` | `false` | 演示文稿导出备注页（与 PDF 导出的同名选项一致），页序与说明见「演示文稿的备注页」。其他模块忽略它，不会因此多导一遍页面。 |
| `ExportOnlyNotesPages` | `false` | 与 `ExportNotesPages` 一起用时只写备注页（PDF 导出的同名选项）。单独给出没有作用。 |

跳过的页不占位：输出页码始终从 1 连续编号（实际写出的页）。全部页都被跳过时导出以 `page-count` 阶段失败，不产生空包。没有内容的页（例如只有背景）仍然会写出：OFD 是固定版式格式，页面的存在就是文档结构的一部分，这与 PDF 导出的 `IsSkipEmptyPages=true` 默认值不同。Calc 的空白页由 Calc 的分页决定（见下一节），不经过这个跳过规则。

### Impress 的分页器属性

sd 的 `getRenderer()` 除了 `PageSize` 还报告 `IsExcluded`（该页是否为隐藏幻灯片，`getRendererCount()` 的页数包含隐藏页）。过滤器只对同时报告 `IsExcluded` 与 `ExportHiddenSlides` 的模块做跳页，其他模块没有这个属性，行为不变。sd 的 `render()` 收到 `ExportHiddenSlides = true` 时才会绘制隐藏页（PDF 导出把同一决定放在 `PDFExtOutDevData::GetIsExportHiddenSlides()` 里）。

**选区的 renderer 序号不是页码。** 选区的 `getRendererCount()` 是 1，这个 0 号 renderer 不是文档的第 1 页：`sd` 把选中的形状按它们所在页的坐标画成输出的一页（`DrawMarkedObj()`，不平移），所以 `getRenderer(0)` 的 `PageSize` 取**承载这些形状的那页**的纸张（`PerPageSize=true` 时），并且**不报告 `IsExcluded`**（选区不是隐藏页）；`render()` 也不拿第 1 页的隐藏状态去跳过一个选区。文档本身的导出不变：序号仍是页号（`IsExcluded`、纸张都按该页）。

### 演示文稿的备注页

备注页是演示文稿的第二组页（每个幻灯片一页），不是第二种文档：只有
`com.sun.star.presentation.PresentationDocument` 服务才会被要求渲染它们。选项名、页序和页集合与 PDF 导出
（`filter/source/pdf/pdfexport.cxx` 的 `ExportNotesPages` / `ExportOnlyNotesPages`）一致：

| 选项 | 页面集合 | 说明 |
|---|---|---|
| 都不传 | 幻灯片 | 缺省行为，产物与加入备注页支持之前**逐字节相同** |
| `ExportNotesPages=true` | 幻灯片 + 备注页 | 先写全部幻灯片，再按幻灯片顺序追加备注页；隐藏幻灯片的备注页同样跳过 |
| `ExportNotesPages=true` + `ExportOnlyNotesPages=true` | 只有备注页 | 包里没有幻灯片，因此不写目录也不写链接注解（目录/链接指向幻灯片，不指向备注页） |

- 两次分页：滤波器分别以 `ExportNotesPages=false` / `true` 调用 `getRendererCount()`，因此幻灯片数和备
  注页数可以不同（sd 的 `SdXImpressDocument::getRendererCount()` 按选项选 `GetSdPageCount(PageKind::Notes)`）。进度条的总数是两侧之和。
- 逐页纸张：备注页用它自己的纸张。sd 的 `getRenderer()` 在 `PerPageSize=true`（OFD 一直传）时返回**该页**
  备注页的尺寸，PDF 导出不传这个选项，仍沿用第一张备注页的尺寸，所以 PDF 的输出没有变化。
- 隐藏页：sd 的 `getRenderer()` 在备注页模式下也报告 `IsExcluded`（该幻灯片是否隐藏），过滤器据此跳过它的
  备注页，与跳过幻灯片本身同步，后面的页不会错位。
- 目录与链接：只由幻灯片那一趟填充「渲染页号 → 导出页号」的映射，所以目录项仍然指向幻灯片（`Dest PageID`
  是同一个页），形状链接也仍写在幻灯片页上。备注页内容按 `render()` 的正常绘制输出（母版、占位符与备注文字），
  与 PDF 导出的备注页是同一份绘制。
- 讲义（每页 2/4/6 张幻灯片的打印版式）**不导出**：它不是 `XRenderable` 的一种页，PDF 导出也不提供；需要讲义
  时应打印成 PDF 再转存。文本范围内的超链接（一个文本框里的部分文字）仍未导出，见「已知限制」。

验收：`validation/run-ofd-navigation.sh` 的第 6 步用同一份样张导出「幻灯片 + 备注页」与「只有备注页」，检查页数、
页序、纸张与目录/链接（`validation/check-impress-notes-ofd.py`），并用 `ofd-engine` 逐页与同选项的 PDF 比较
（96 dpi，幻灯片 0.235–0.405 %、备注页 0.049–0.055 %）。单元测试见 `filter/qa/ofd/ofdexport.cxx` 的
`testNotesPagesAreAppended`、`testNotesOnlyPages`、`testNotesPagesOfHiddenSlidesAreSkipped`、
`testNotesPagesNeedAPresentation`、`testCommandLineFilterOptionsAreRead`。

### Calc 的分页与打印选项

Calc 的 `ScModelObj` 实现同一套 `XRenderable`，过滤器对它的调用与 `filter/source/pdf/pdfexport.cxx` 相同：`getRendererCount()` 决定页数，`getRenderer(i)` 给出该页的 `PageSize`，`render(i)` 把一页画到同一个 `VirtualDevice` 上。

| 选项 | Calc 的行为 | 过滤器 |
|---|---|---|
| `RenderDevice` | 打印布局与绘制使用的输出设备（`lcl_GetRenderDevice()`），同时决定记录的 `MapMode` | 传 1/100 mm 记录设备 |
| `PerPageSize` | Calc 不读取该选项：`getRenderer()` 始终返回该页页面样式的纸张尺寸（`ScPrintFunc::GetPageSize()`），所以 A4 纵向、A4 横向与 A3 横向混排时逐页 `PhysicalBox` 直接来自页面样式，而不是整份文档打印区域的尺寸 | 传 `true`（sd 需要；对 Calc 无影响，也不改变 PDF 输出） |
| `IsFirstPage` / `IsLastPage` | 只用于标记 tagged PDF 的 workbook 结构起止 | 逐页设置，与 PDF 相同 |
| `IsSuppressEmptyPages` | 是否跳过空白页，缺省 `true`（`ScModule` 的 `SkipEmpty` 缺省值相同） | 由 FilterData 透传，不传时与 PDF 的缺省一致 |
| `IsSkipEmptyPages` | Calc 不读取（Writer 的选项） | 传 `false`，对 Calc 无影响 |
| `PrintContent` / `IsOnlySelectedSheets` / `PageRange` / `PrintRange` / `EvenOdd` / `SinglePageSheets` | 打印内容、页范围、奇偶页与“每表一页”，读取位置是 `FillRenderMarkData()` 与 `getRendererCount()` | 由 FilterData 按同名同类型透传（`PageRange` 是 `string`，`SinglePageSheets` 是 `boolean`，其余是 `long`）；不传时不加，即全部工作表、全部页面，与 PDF 的缺省一致 |
| `View` | 打印视图的控制器，`PrintContent=1` / `IsOnlySelectedSheets` 用它取选中的工作表 | 由 FilterData 透传；不传时“选中的工作表”退化为全部工作表 |
| `Selection` | 替换整份文档作为分页对象（`FillRenderMarkData()`）；可以是单元格区域、对象或模型 | 由调用方通过 FilterData 提供，缺省为文档 |

选项只在调用方给出时加入渲染选项，所以**不传时导出的 OFD 与加入这些选项之前逐字节相同**（`validation/run-calc-ofd-acceptance.sh` 用两次 `--convert-to` 比较字节，并在同一份样张上核对默认导出仍是 12 页且与 PDF 逐页一致）。与 PDF 导出的关系：

- `Selection`、`PageRange`、`SinglePageSheets` 是 PDF 导出也从 FilterData 读的选项（`pdfexport.cxx`），两边的同名选项得到同一分页；
- `PrintContent`、`PrintRange`、`EvenOdd`、`IsOnlySelectedSheets`、`IsSuppressEmptyPages`、`View` 只有打印对话框会设置，PDF **导出**忽略它们（PDF 的 `aRenderOptionsVector` 只带 `PageRange` 与 `SinglePageSheets`），所以对 OFD 而言是超集：不传时与 PDF 完全一致，传了才多出一种页集合；
- Calc 只在 `PrintRange=1`（“打印指定页”单选）时读 `PageRange`，PDF 导出自己按页范围取页，所以过滤器在只给 `PageRange` 时补一个 `PrintRange=1`；
- `PageRange` 与 `EvenOdd` 同时给出时 Calc 只应用奇偶页（`getRendererCount()` 先返回奇偶页数并跳过页范围），与打印对话框相同；
- `SinglePageSheets=true` 时 Calc 忽略 `PageRange`，页数是工作表数，隐藏表也输出（与 PDF 相同）。

Calc 的原生打印语义因此原样保留（与 PDF 导出走同一条路径）：

- **打印区域**：每张表的 `table:print-ranges`（可多个）决定分页范围；没有打印区域的可见表按使用区域打印。
- **页面样式、纸张与方向**：每张表的页面样式决定纸张、方向、页边距、页眉页脚与缩放，`getRenderer()` 逐页报告这些值。
- **缩放与分页模式**：`ScaleToPages`（缩放到 N 页）以及 `ScaleToPagesX/Y`（横向/纵向页数）由 `ScPrintFunc` 计算，页序与 PDF 相同。
- **多工作表的页序**：按工作表顺序、表内按页面顺序；页脚中的页码字段按表重新计数（与 PDF 相同）。
- **重复标题行与标题列**：`table:table-header-rows` / `table:table-header-columns` 由 Calc 在每一页重绘，包括横向分页时的右半页，OFD 侧不需要额外处理。
- **空白页与空白工作表**：
  - 只含重复标题行/列的页不是空白页，PDF 会写出，OFD 同样写出；
  - 完全空白的打印页由 Calc 的 `SkipEmpty` 跳过，PDF 与 OFD 都不写出；
  - 没有任何可打印内容的可见工作表不产生页；
  - 整份工作簿都没有内容时，Calc 的 `render()` 在 `nTotalPages == 0` 时关闭 `SkipEmpty`，PDF 与 OFD 都是 1 页（缺省纸张）。
- **隐藏工作表**：Calc 的原生规则是"隐藏表没有打印区域就不打印，有打印区域的隐藏表照常打印"（`ScPrintFunc::Construct()`），PDF 与 OFD 都遵守。缺省的整份文档导出因此不包含隐藏表；要显式导出隐藏表，用 `Selection` 传入该表的单元格区域，或用 `SinglePageSheets=true`（该模式按工作表出页，隐藏表也算一张）。
- **取消与零页**：过滤器在每页之间检查 `cancel()`；`getRendererCount()` 抛异常或返回 ≤ 0（例如传入的选择不被 Calc 接受）时以 `page-count` 阶段失败，不写出目标文件。

## 映射规则

单位：页面毫米，原点左上，Y 向下。对象用 `Boundary`（页面坐标的轴对齐外接矩形）+ `CTM` 定位：`page = Boundary.topLeft + CTM * local`。

录制设备是 `MapUnit::Map100thMM` 的 `VirtualDevice`，并和 PDF 导出（`vcl::PDFWriterImpl`）一样设置 720 dpi 的参考设备（`VirtualDevice::RefDevMode::PDF1`）。模块会把要画的边框、单元格矩形和表格线对齐到**绘制设备**的像素：没有参考设备时虚拟设备报告屏幕分辨率，Writer 的 0.02 cm 边框就会被对齐成 96 dpi 的一个像素（0.26 mm），单元格矩形也会偏移半个像素。设置参考设备后，OFD 里的线宽、虚线节距与矩形位置和同一次 PDF 导出一致（`validation/run-writer-table-ofd.sh` 断言 0.01/0.02/0.03/0.04/0.09/0.12 cm 的线宽与两种虚线节距），而分页/行高不受影响（布局用的是文档自己的参考设备）。

| 绘制操作（VCL metafile） | OFD 元素 | 说明 |
|---|---|---|
| `TEXTARRAY` / `TEXT` / `STRETCHTEXT` | `TextObject` | `Size` 为字体高度（mm），`DeltaX` 写逐字宽度（由记录的 dx 数组得到，缺少时用同字体度量），`HScale` 写记录字体的字符缩放，`Weight`/`Italic`、`FillColor`/`StrokeColor`；竖排 run 改写成 `ReadDirection`/`CharDirection`/`DeltaY`，RTL run 写 `ReadDirection="180"`，见「竖排与从右到左文本」；字体族名见「字体与符号」 |
| 符号字体的私用区文字（OpenSymbol/Symbol/Wingdings 的 U+F000..U+F0FF） | 有字形时 `PathObject`（填充字形轮廓），否则仍是 `TextObject` | 见「字体与符号」 |
| 字体为轮廓（`Font::IsOutline`，Draw 的「空心字」） | `PathObject` | 用 `OutputDevice::GetTextOutlines()` 取字形轮廓，只描边不填充，字腔保留为轮廓内环；VCL 对空心字同样画装饰线与着重号（`ImplDrawTextDirect()`），所以装饰照常输出 |
| 字体装饰：下划线 / 删除线 / 上划线（`Font::GetUnderline`、`GetStrikeout`、`GetOverline`） | `PathObject` | 见「文本装饰」一节。实线/双线/粗线写直线，点线/虚线/长虚线/点划线写 `DashPattern`，波浪线写三角波折线；线宽、偏移、颜色均来自字体度量和 `TEXTLINECOLOR`/`OVERLINECOLOR` |
| 着重号（`Font::GetEmphasisMark`） | `PathObject` | 每个非空白字符一个圆点/圆环/重音符号，按 `style` 与 `PosAbove`/`PosBelow` 定位；文字仍是可选中的 `TextObject` |
| 阴影 / 浮雕（`Font::IsShadow`、`GetRelief`） | 偏移的字形轮廓 `PathObject` | 用 `GetTextOutlines()` 画偏移副本并填充，正文仍是可选中的 `TextObject`，不重复选中的文字 |
| `TEXTLINE`（`OutputDevice::DrawTextLine()`） | `PathObject` | 动作自带位置和宽度，装饰几何与字体属性走同一条路径 |
| `TEXTFILLCOLOR`（文字背景） | `PathObject`（填充） | 文字背景有两个来源，VCL 只用其中一个：`MetaTextFillColorAction` 的设置态（`SetTextFillColor()` 带参）和 `FONT` 动作里的字体填充色（`Font::IsTransparent()` 为假时的 `GetFillColor()`，Calc/Impress 的字符背景就走这条）。两者都在文字之前画升部到降部的背景矩形，每个 run 只画一次；未设置或 `SetTextFillColor()` 无参数时不画。Writer 的字符高亮/底纹由 `SwTextPaintInfo::DrawBackBrush()` 自己 `DrawRect`、字体填充色保持透明，因此不会重复 |
| `POLYLINE` / `POLYGON` / `POLYPOLYGON` / `RECT` / `ROUNDRECT` / `ELLIPSE` / `LINE` | `PathObject` | 贝塞尔段写 `B`，闭合写 `C`；线宽 0 视为 hairline。`POLYLINE` 与 `LINE` 的 `LineInfo` 线型写成 `DashPattern`：虚线/点线的段长按 map mode 的**精确比例**换算成毫米，不先把小数逻辑单位取整（1/100 mm 录制里 0.4 与 0.45 的段长是 0.004 与 0.0045 mm，取整会让整条线变成实线）；`LineInfo::GetLineCap()` 写成 `Cap="Butt"/"Round"/"Square"`，因为 VCL 画粗虚线时也按记录在 `LineInfo` 里的线帽收尾。`LineInfo` 的 Join 不映射（见「已知限制」） |
| `BMPSCALE` / `BMPEXSCALE` / `BMPSCALEPART` / `BMPEXSCALEPART` / `BMP` / `BMPEX` | `ImageObject` | 图片按 PNG 写入资源；`CTM` 为单位方块到目标框的缩放；交集裁剪先按裁剪区裁切位图再定位。VCL 用负的目标宽高表示镜像（`AdjustTwoRect`），映射时按同一翻转换算裁剪区并把位图翻转，OFD 侧不使用负 `CTM`；目标框由记录的点与尺寸直接构成（`toMMBox()`，负宽高向点的左侧/上方展开），不走 `tools::Rectangle(point, size)` 的闭区间右边界，否则镜像图片的框会窄两个逻辑单位。`BMP*SCALEPART` 的源矩形按 `AdjustTwoRect()` 的语义处理：源超出位图时裁到位图，并按 VCL 的**设备像素**重算目标框（源/目标像素区间是闭区间，用 `(dest-1)/(src-1)`；镜像时先按镜像坐标取源、再把裁出的像素翻转），因此可见像素落在 VCL 实际绘制的位置，而不是按比例拉伸；记录 DPI 未知时保留早期的比例换算。旋转不写进 `CTM`：VCL 记录旋转图片时已经把它栅格化成旋转后的位图（`OutputDevice::DrawTransformedBitmapEx()`），所以 OFD 里是一张轴对齐的 PNG（四周透明），任意角度的清晰度由记录时的源像素分辨率决定，90/180/270 度与镜像在像素上是无损的 |
| `WALLPAPER`（纯色） | `PathObject` | 页面底色 |
| `CLIPREGION` / `ISECTRECTCLIPREGION` / `ISECTREGIONCLIPREGION` / `MOVECLIPREGION` | `Clips` | 裁剪在页面坐标维护，写对象时反变换到对象局部坐标；覆盖整个对象或整页的裁剪不写出 |
| `Transparent`（单多边形 + 百分比） | `PathObject` + `Alpha` | 透明度可表达 |
| `FLOATTRANSPARENT` + 均匀遮罩 | 子对象 + `Alpha` | 遮罩按 VCL 语义取灰度的亮度（亮度×强度 = 透明度）。组的坐标按 `GDIMetaFile::Play(rOut, rPos, rSize)` 的语义换算：内部 metafile 的首选原点落到外层目标矩形左上角，首选尺寸缩放到目标矩形（首选 scale 不参与，`GDIMetaFile::Play()` 缩放的是整个首选尺寸）。该映射写成组内 `MAPMODE`，因此文字大小、线宽、内部裁剪与几何一起换算，重叠判定与实际写出使用同一套状态，外层裁剪仍在页面坐标下应用。组的可见范围取 VCL 组缓冲区（目标矩形 ∩ 页面 ∩ 外层裁剪），组内对象按它裁剪。对象的重叠判定用**裁剪后的可见范围**：对象自身或组内 clip 挡掉的部分不参与相交，否则被裁掉大半的渐变会让本来互不覆盖的同组对象误判重叠、把整组栅格化。组内另录制的 `MAPMODE` 按 `OutputDevice::SetMapMode()` 的语义叠加（见“已知限制”）。对象互不重叠时逐对象写 `Alpha`，合成结果与组一致 |
| `FLOATTRANSPARENT` + 对象重叠 | 组级合成的 `ImageObject` | 重叠对象逐对象混合会多叠加一次，因此先把整组按 VCL 绘制到带 alpha 的设备再写出，`Alpha` 直接取自实际渲染 |
| `FLOATTRANSPARENT` + 非均匀遮罩（渐变） | 重放整条动作的 `ImageObject` | 用 `MetaFloatTransparentAction::Execute()` 在 300 dpi 的 alpha 设备上重放内部 metafile、外层遮罩、位置与尺寸，像素 alpha 即 VCL 的遮罩结果 |
| `GRADIENT`（连续 `LINEAR`/`AXIAL`/`RADIAL`） | `PathObject` + `AxialShd`/`RadialShd` | 动作矩形成为路径的几何，渐变是它的填充，坐标写对象局部坐标（`Boundary` 左上为原点），`placement` 用页面 mm，不写 `CTM`。矩形先按 map mode 换算到页面 1/100 mm，再在页面坐标里求渐变的几何：VCL 在 `OutputDevice::DrawGradient()` 里先把它转成设备像素再调用 `Gradient::GetBoundRect()`，所以非等比 map mode 会先缩放矩形，半径是**页面矩形**对角线的一半、轴向也在页面坐标里旋转。`GetSteps()==0` 时 VCL 的渐变是连续的，可以直接写成 shading；`LINEAR` 的起点在矩形上边、终点在下边，`AXIAL` 镜像（两端是结束色、中间是起始色），`RADIAL` 的圆心由 `OfsX`/`OfsY` 给出、半径是矩形对角线的一半，`Border` 变成首/末 stop 的 offset，`StartIntensity`/`EndIntensity` 按 VCL 的整数折算缩放 stop 颜色，角度按 `Gradient::GetBoundRect()` 与 `Polygon::Rotate()` 的语义换算（0° 上→下、90° 左→右、180° 下→上、270° 右→左）。裁剪只限制可见范围（写 `Clips`），不改变渐变的坐标；与 clip 求交为空时不写对象并记录 `gradient-fill` 降级 |
| `GRADIENTEX`（连续 `LINEAR`/`AXIAL`/`RADIAL`） | `PathObject` + `AxialShd`/`RadialShd`，`Rule="Even-Odd"` | 多边形渐变（Draw/Impress/Calc 图表里的非矩形填充、曲线填充也是这一种：drawinglayer 记录 `PolyPolygonGradientPrimitive2D`）与矩形渐变共用同一套 `toGradient()` 换算，区别只在几何：动作的 poly-polygon 成为路径，`Boundary` 是它的包围盒，几何写“页面坐标 − 包围盒原点”，shading 的起终点也换算到同一局部坐标。渐变轴按 VCL 的语义取自 poly-polygon 的包围盒（`ClipAndDrawGradientMetafile()` 把 shading 画在包围盒上），所以非矩形形状的渐变方向是包围盒的方向。子路径一律显式闭合（`C`），填充规则写 `Even-Odd`（VCL 的 `vcl::Region(polyPoly)` 是奇偶填充），带孔的多边形因此正确地透出底色。裁剪与矩形渐变一致：`GRADIENTEX` 动作上生效的是**记录的裁剪**（`Clips` 只限制可见范围，几何与 shading 仍是整个多边形），全部落在裁剪外时不写对象；VCL 为重放同一个 shading 而录在 `GRADIENTEX` **之后**的多边形裁剪（`Push`/`ClipRegion(多边形)`/`GRADIENT`/`Pop`）不是对象的裁剪，它随整个 `XGRAD` 序列一起去掉。`GetSteps()>0`、`ELLIPSE`/`SQUARE`/`RECT` 等没有对应 shading 的情况仍走栅格化，且只重放一次（紧随其后的包围盒渐变属于同一块像素，一并去掉；只有重放没有产出对象时才保留后续动作） |
| `GRADIENT`（`ELLIPSE`/`SQUARE`/`RECT`、`GetSteps()>0`）/ `GRADIENTEX`（同样不支持的样式）/ `HATCH` / `MASK*` / `EPS` / `ARC` / `PIE` / `CHORD` | 局部栅格化 `ImageObject` | 只把**动作自身的几何范围**（`GRADIENT` 用 `GetRect()`，`GRADIENTEX`/`HATCH` 用 `GetPolyPolygon()` 的包围盒，`MASK*` 用目标点/尺寸或目标矩形/源矩形，`EPS` 用点位尺寸）与当前裁剪求交的结果在 300 dpi（上限 2048×2048 像素）栅格化，原样执行记录的动作，不影响页面其余部分。裁剪只限制范围，不作为填充形状。重放时图像的页面原点同时使用记录 map mode 的单位、缩放和 origin（例如 Calc 图表以图表左上角为 origin 记录内部坐标），否则重放的内容会整体偏移到图表外。原尺寸 `MASK` 的动作只记录位图和点，VCL 用记录设备的 DPI 把像素换成逻辑尺寸；导出时按同一 DPI 先算出尺寸再以 `MASKSCALE` 语义重放，否则 300 dpi 缓冲区会把蒙版画得过大而只剩左上角（记录 DPI 未知时退回历史的一像素一逻辑单位）。离散（`GetSteps()>0`）渐变保持栅格化，因为色带本身是它的外观；OFD 没有椭圆/方形/矩形渐变 |
| `LINECOLOR` / `FILLCOLOR` | 状态 | `OutputDevice::SetLineColor()` / `SetFillColor()` 不带颜色时记录的是黑色占位值，必须看动作的 `IsSetting()`：非设置态表示“无线条/无填充”，否则 Writer 的页面背景会被写成整页黑矩形 |
| `TEXTLINECOLOR` / `OVERLINECOLOR` / `TEXTCOLOR` / `TEXTFILLCOLOR` / `FONT` | 状态 | 文本颜色、装饰线颜色、文字背景色和字体属性都是后续文字动作的状态；`FONT` 会像 `OutputDevice::SetFont()` 一样整体替换字体（含文字背景的填充色） |
| `COMMENT` / `TEXTALIGN` / `TEXTLANGUAGE` / `REFPOINT` / `PIXEL` / `POINT` | 忽略 | 无 OFD 对应或仅为设备状态 |
| `LAYOUTMODE` | 状态 | `BiDiRtl` 位说明该 run 是 RTL 段落的一部分，见「竖排与从右到左文本」；其余位仍被忽略 |

字体高度和 dx 数组都是录制时的 map mode 逻辑单位（Writer 为 twip，Draw/Calc/Impress 通常为 1/100 mm），映射时统一换算为毫米。VCL 的 dx 数组是字符的**累积位置**，不是逐字宽度，`DeltaX` 必须写相邻位置之差；最后一个字符的宽度由最后一个位置减前一个位置得到。

HarfBuzz 会把 `fi`、`ffi` 等连字排版成一个字形，VCL 的 `CommonSalLayout::GetCharWidths()` 按**字素簇**（`BreakIterator` 的 `SKIPCELL` 单元）分摊连字宽度，所以真实录制出的 dx 数组通常已经是逐字素簇的 advance。映射器沿用同一个字素簇划分：一个字形没被录制侧拆开时（相邻的若干字素簇 advance 都是 0），才把首簇的宽度按各簇测量宽度分摊，整段文字的总宽度保持不变。一个**字素簇内部**的多个码位（分解的韩文 한、带肤色修饰符的 emoji、基字符 + 组合重音）保留 VCL 记录的 advance：首码位带宽度、其余为 0，阅读器会把它们作为一个字形簇一起排版；组合标记、零宽空格/连接符、双向控制符等真正的零宽字符（Unicode 类别 `Mn`/`Me`/`Cf`/`Cc`）也保留 0。段首的 0 advance 不会补出测量宽度，因此录制总宽和后续字素簇的位置都不变。代理对在分摊前已合并为一个字符；含负 advance 的 RTL run 不做分摊，保持 VCL 记录的原始顺序。逐词下划线、着重号的逻辑下标同样作用在合并后的字符上，不再按 UTF-16 码元切片。

字符缩放（Writer 的「字符缩放」「缩小字体填充」、EditEngine 的比例宽度）也是字体状态：VCL 把请求的平均字宽写进字号宽度（`Font::GetAverageFontWidth()` 就是 `Font::GetFontSize().Width()`），Writer 的 `SwFntObj::CreatePrtFont()` 和 `ImpEditEngine::SeekAndSetFonte()` 在记录字体时写入缩放后的字宽。非 Windows 平台上字宽就是水平字号，VCL 按 `字宽 / 字高` 拉伸字形（`LogicalFontInstance::GetScale()`，`m_nAveWidthFactor` 为 1），drawinglayer 的 `getVclFontFromFontAttribute()` 也把同一比值叫 `FontScaleX`；映射器因此用毫米字号的 `字宽 / 字高` 作为 `TextObject` 的 `HScale`。字号的两个分量都经过 map mode 换算，所以各向异性 map mode 的 `ScaleX / ScaleY` 也一并包含在内。Windows 的字宽以字体的平均字符宽度为单位，那里按同字体在平均字宽为 0 时的度量取自然字宽再求比值（与 PDF 导出同一算法）。`HScale` 只作用于字形轮廓：`DeltaX` 已经是缩放后字体的逐字宽度，不能再乘一次；`Size` 仍是垂直字号。比例与 1 的差小于 1e-4 时视为普通文本，不写 `HScale`。实测 Writer/Impress 的 50 % 缩放记录为字宽 247、字高 494，`HScale` 为 0.5，与 PDF 导出的文本矩阵 `0.5 0 0 1` 和 `DeltaX` 总宽度（7.39 mm）一致。

### 竖排与从右到左文本

三个模块记录文本的方式不同，导出因此先看**录制侧**的方向信息，再看文本本身：

| 形态 | VCL 记录 | OFD 输出 |
|---|---|---|
| Writer 竖排页面（`style:writing-mode="tb-rl"`） | `FONT` 的 `vertical=1`、`orientation=2700`，`TEXTARRAY` 的累积 dx 沿列方向递增，每列一个 run（列序从右到左） | `ReadDirection="90"`，`DeltaY` 逐字，`CharDirection` 按字形方向（CJK 0、拉丁/数字 90） |
| Impress 竖排文本框（图形样式 `tb-rl`） | 同上，`orientation=-900`（即 2700），每行一个 `TEXTARRAY` | 同上 |
| Writer 的「文字旋转 90°/270°」、Draw/Impress 的旋转文本 | `vertical=0`、`orientation=900`/`2700`，`TEXTARRAY` 沿 x 方向 | 保持现有映射：`CTM` 旋转 + `DeltaX`，**不**写成竖排 |
| RTL 段落里的 run（`LAYOUTMODE` 带 `BiDiRtl`，文本首强字符为 RTL） | Writer：`LAYOUTMODE 3`（`BiDiRtl` + `BiDiStrong`），`TEXTARRAY` 按逻辑序、累积 dx 递增，起始点是**行尾**（VCL 从右往左画）；EditEngine（Draw/Impress/Calc）与 drawinglayer：`LAYOUTMODE` 另有 `TextOriginLeft`（见下），起始点是 run 的**左端** | `ReadDirection="180"`，字符保持逻辑序，每字一个带绝对 `X` 的 `TextCode` |
| RTL 段落里的拉丁 run | `LAYOUTMODE 2`（只有 `BiDiStrong`） | 普通横排输出，不写 `ReadDirection` |
| Calc 竖排（堆叠）单元格 | **只有逐字形 `TEXTARRAY`**（每字一个动作，字体 `vertical=0`、`orientation=0`），布局信息已在录制时丢失 | 每个动作照旧导出为一个 `TextObject`，位置来自记录的点，字形保持直立（与 PDF 一致）；不推断竖排 |
| Calc 旋转单元格（`style:rotation-angle`） | `FONT` 的 `orientation=900`/`2700`，单个 `TEXT` 动作 | 与 Writer 旋转文本相同：`CTM` 旋转 + `DeltaX` |

竖排 run 的细节（`addVerticalTextObject()`）：

- 只有 `Font::IsVertical()` **且** 字体方向是 90° 的整数倍时才算竖排：录制侧的竖排一定带这个方向（`SwitchHorizontalToVertical()` 把文本空间的 +x 映射到页面 +y），没有方向的 `IsVertical()` 字体不是竖排录制。
- 沿列方向：`ReadDirection="90"`，`DeltaY` 写每字的列内 advance（与 dx 数组一致，正值）。
- 字形方向：`CharDirection` 是**每个 `TextObject`** 的属性，所以一个 run 按字形方向拆成若干对象。Unicode 竖排方向为 `U`/`Tu` 的字符（CJK、假名、全角标点等）保持直立，`CharDirection` 为 0；其余字符（拉丁字母、数字、`Tr` 类）按字体方向旋转，`CharDirection` 为 90（VCL 在 `GenericSalLayout` 里对 TTB 子 run 把方向加 90°，所以 `orientation` 2700 的字形在页面上是直立的，拉丁字母则骑在列轴上）。
- 列轴与盒：记录的点是 run 的原点。旋转字形以该点为基线，直立字形以该点为中心并偏向升部一侧（VCL 的竖排原点，实测偏移为 `(升部-降部)/2`）；`Boundary` 因此跨列为 `[轴-降部, 轴+升部]`、沿列为 run 长度，`CTM` 不写。

RTL run 的细节：

- 判定：`LAYOUTMODE` 的 `BiDiRtl` 位 + 文本的第一个强字符是 RTL（`u_charDirection()`）。只看布局标志会把 RTL 段落里的拉丁 run 也反转。
- 位置取决于**录制点在哪一端**，而这个信息 VCL 自己就写在 `LAYOUTMODE` 里：`ComplexTextLayoutFlags::TextOriginLeft` 表示记录的点是 run 前进框的**左端**，没有它则表示从**右端**记录。`ReadDirection="180"` 让 run 从记录点向左展开，所以只有右端录制的 run 才把 `Boundary` 整体左移一个 run 宽度（`addTextObject()` 里的 `bTextOriginLeft`）。
  - Writer 的 RTL portion 从行尾记录（`LAYOUTMODE` 为 `BiDiRtl|BiDiStrong`，没有起点标志），要左移。
  - EditEngine（Draw/Impress 的文本框与大纲、Calc 的 EditEngine 文本）在 `ImpEditEngine::ImplInitLayoutMode()` 里一律加 `BiDiRtl|TextOriginLeft`，drawinglayer 的 `VclProcessor2D::processTextSimple()` 也一样，它们从 run 的左端记录，**不能**左移；按 Writer 的约定处理会把整段 RTL 文本推到左边一个 run 宽度（Draw 实测偏移 35.5 mm，落到文本框外）。
- 每个字符一个 `TextCode`：VCL 的 dx 是逻辑序的累积宽度，字符 i 的墨迹起点是 `run 起点 ± 累积(i)`，而 OFD 的 `DeltaX` 是“画完本字后前进的宽度”，两者错开一个字宽，无法用一个 `DeltaX` 数组表达。逐字写绝对 `X` 后，阅读器（以及 ofd-engine）得到的位置与 VCL 一致，文本顺序仍然是逻辑序，**不会二次反转**。两种起点录制的逐字 `X` 都是 `run 宽度 - 累积(i)`（对象局部坐标），差别只在 `Boundary` 与 `CTM` 的定位。
- `DeltaX`/`DeltaY` 不出负值。

检查入口：`validation/run-ofd-vertical.sh`（`make-vertical-samples.py` 生成 Writer/Impress/Calc 竖排与 RTL 样张，`check-ofd-vertical.py` 检查 `ReadDirection`/`CharDirection`/`DeltaY`/字符顺序，再与原生 PDF 逐页渲染比对）；Draw 的竖排与 RTL 在 `validation/run-draw-ofd.sh` 里用同一脚本的 `draw-vertical`/`draw-rtl` 用例检查（`draw-rtl` 还断言 RTL 对象不会跑到文本框左侧，防的正是起点约定回归）。

### 字体与符号

`PublicRes.xml` 只写字体族名（`FontName`/`FamilyName`，`Bold`/`Italic` 是 run 的属性），字体不嵌入。族名来自 `vcl::Font::GetFamilyName()`，为空时按下面的顺序补齐，**不会写出空的 `FontName`/`FamilyName`**：

1. 记录下来的族名（去掉首尾空白）原样写出：`Liberation Serif`、`宋体` 这类名字不会被替换；
2. 没有族名时看字体的通用族（`Font::GetFamilyType()`）：`FAMILY_MODERN` → `DejaVu Sans Mono`，`FAMILY_ROMAN` → `DejaVu Serif`，其余（`SWISS`/`SCRIPT`/`DECORATIVE`/`SYSTEM`/未知）→ `DejaVu Sans`；
3. run 里有 CJK 字符时改用 CJK 族：`Noto Sans Mono CJK SC`（等宽）、`Noto Serif CJK SC`（衬线）、`Noto Sans CJK SC`（其余）。

`vcl::Font` 没有独立于族名的“字体名”，样式名（`Bold`、`Italic`）不是族名，所以回退链跳过它，直接选通用族。字体表按 `(族名, Bold, Italic)` 去重，回退结果是确定的，因此同一个无名字体只会登记一次。字体族名真的为空时（drawinglayer 的 `FontAttribute` 没有族名、别的程序录制的 metafile、`PublicRes` 没有 `FontName` 的 OFD 输入），包写入层还有一个保底：`Package` 用 `filter::ofd::fallbackFontFamily`（`DejaVu Sans`）代替空串，保证 `PublicRes` 里不会出现空名字。

符号字体的处理（Writer/Impress 的项目符号、导入的 Wingdings/Webdings 文字）：

- 现在 Writer/Impress 的默认项目符号是普通 Unicode 字符（`U+2022`、`U+25E6`、`U+25AA`，字体 OpenSymbol/StarSymbol），所以它们仍是 `TextObject`；阅读端没有 OpenSymbol 时按 Unicode 字符找到替代字形，项目符号不会消失。
- 旧文档里的项目符号是 OpenSymbol 的私用区码位（`U+F0B7`、`U+F0A7`），导入的二进制文档是 Wingdings/Symbol 的私用区码位（`U+F06C`、`U+F0FC`）。这些码位只有记录时用的那个字体才有，包不嵌入字体，所以读取端没有该字体时画不出来。映射器因此把**记录侧真有字形的**这类 run 写成填充的字形轮廓（`PathObject`，复用装饰用的 `GetTextOutlines()` 路径，按记录的字距定位，`Fill` 有、`Stroke` 无，反锯齿轮廓的内环由非零环绕规则成为字腔），项目符号因此在任何阅读端都可见、位置不变；文字不再是可选中的文本对象，而这正好是项目符号的语义。
- 「真有字形」用返回的轮廓判断：把一个非字符（`U+10FFFF`）的轮廓当作该字体的替代字形，run 的每个字形都与之同形时说明字体没有该码位（例如当前 LibreOffice 的 OpenSymbol 把项目符号放在 `U+2022`，没有 `U+F0B7` 的字形），此时保留 `TextObject` 并记录一次 `text-symbol` 降级，交给有符号字体的阅读端去画。LibreOffice 自己的 PDF 导出对这种 run 画的是替代框，保留文字至少不会比它差。

### 文本装饰

VCL 在 `OutputDevice::ImplDrawTextLines()` 里把下划线、删除线、上划线直接画到设备，不生成 `MetaTextLineAction`，因此这些装饰只能从 `FONT` 动作里的字体属性还原。映射器不依赖固定偏移，而是按字体度量计算（`TextLineMetrics`）：

- 线厚、偏移、双线间距来自 `FontMetricData::ImplInitTextLineSize()` / `ImplInitAboveTextLineSize()` 的公式。公式里的单位是**录制设备的整数像素**，所以映射器额外用一个与录制设备同分辨率的 `VirtualDevice`（`SetReferenceDevice(GetDPIX(), GetDPIY())`）+ `MapMode(MapPixel)` 取整数字体度量，算出整数 `nLineHeight=((descent*25)+50)/100`、`nBLineHeight=((descent*50)+50)/100`（与单线相等时 +1）、`n2LineHeight=((descent*16)+50)/100`、`nMin2LineDY=1+DPIY/150`、`underlineOffset=descent/2+1`，再乘 `25.4/DPI` 换算成毫米。`ofdexport` 传录制设备的 `GetDPIX()/GetDPIY()`（W1 之后是 720 dpi 参考设备），因此 6 pt 这类小字号的双下划线间距是 VCL 在 720 dpi 下的 5 像素（0.1764 mm），而不是把 1 个像素当成 1/300 英寸得到的 0.169 mm。
- 没有录制分辨率时（只重放 metafile 的调用方、单元测试的默认构造）保留历史上的毫米公式：`FontMetric`（1/100 mm）的升部、降部、内部行距直接参与运算，“1 个设备像素”取 1/300 英寸，输出与引入本能力之前逐字节相同。
- OFD 画的是描边线，VCL 画的是一条从 `underlineOffset` 往下的矩形：线画在矩形的**中线**上（与 PDF 导出 `PDFWriterImpl::drawStraightTextLine()` 加半个线厚一致）。只在拿到录制分辨率时这样放置，历史路径仍把线画在矩形上边缘。
- 波浪线同样使用录制设备的整数像素：峰谷高度取 `GetWavelineUnderlineSize()` 的回退公式（降部小于 6 像素时取 1/2/3 像素，否则取 `(descent*50+50)/100`），线厚取 `DPI/300` 像素，双波浪线按 `ImplDrawWaveTextLine()` 的整数算法分成两段（每段至少 2 像素，两段间至少一条线厚）。没有录制分辨率时仍用 1/300 英寸像素和历史毫米位置。
- 线的横向范围来自本次 run 的实际 advance（`TEXTARRAY` 的 dx 数组，缺失时用同字体度量），`IsWordLineMode()` 时按空格切分为每个单词一段。
- 下划线在 `Font::IsUnderlineAbove()`（竖排日文）时改用“上方”的一组度量，画在基线以上，与 `ImplDrawTextLines()` 传给 `ImplDrawTextLine()` 的 `bUnderlineAbove` 一致；其余情况画在基线以下。
- 装饰几何先在文字局部坐标（基线为原点、Y 向下）生成，再用字体 `Orientation` 旋转并平移到基线，旋转文字的装饰与文字保持同一方向。
- 装饰与文字共用同一套字体度量，所以 `Font::IsOutline()` 的 run（字形轮廓 `PathObject`）也输出装饰线和着重号。
- 点线为“线厚实、线厚空”，虚线为 1 mm / 0.5 mm，长虚线为 2 mm / 1 mm，点划线、双点划线按 VCL 的段序；实线/粗线/双线用直线（双线两条 `PathObject`），波浪线用与 VCL 同形的三角波折线（峰谷高度取度量值）。
- 颜色：下划线用 `TEXTLINECOLOR`（未设置时用文字颜色），上划线用 `OVERLINECOLOR`（未设置时用文字颜色），删除线始终用文字颜色，与 `ImplDrawTextLine()` 的规则一致。
- 着重号按 `FontEmphasisMark::Style`（圆点/圆圈/圆片/重音）与 `PosAbove`/`PosBelow` 生成填充几何；圆圈用两个同心圆 + `Rule="Even-Odd"` 得到圆环。与 `vcl::font::EmphasisMark` 一样，与文字之间的空隙取 `1 + DPIY/300` 个录制设备像素，只在剩余空间足够（`height - markSize >= 2 * gap`）时加入；圆点另有半个 emphasis 行高的偏移，`PosBelow` 时同样生效。
- 阴影/浮雕用偏移的字形轮廓填充几何（颜色规则同 `ImplDrawSpecialText()`：黑字用亮灰阴影、浮雕黑字改画白色），正文仍是 `TextObject`，文字保持可选、不重复。

对象顺序即记录顺序，图层顺序因此与页面绘制顺序一致。

表格（Writer 的跨页拆行、重复标题行、合并单元格、单元格文字裁剪，Calc 的重复标题行与合并单元格）全部由模块绘制成普通图元：边框是带 `LineInfo` 的 `POLYLINE`（虚线/点线写 `DashPattern`，双线是两条细线），单元格底色是 `RECT`，文字是 `TEXTARRAY`。导出侧不需要也不应该有表格模型；`Clips` 用来保留 Writer 给单元格文字设置的裁剪区（行高固定、文字超出时）。验收见「测试与验证入口」的 `validation/run-writer-table-ofd.sh`。

降级通过 `Package::addWarning()` 记录（页码、种类、原因），每种降级每页只记一次；`LO_OFD_DEBUG=1` 时同时把每页的动作直方图与降级种类写到 stderr。`ofd-engine` 的 `warnings` 也可以验证读取端是否遇到不支持内容。

## 包结构

```
OFD.xml
Doc_0/Document.xml          MaxUnitID、PageArea、PublicRes、DocumentRes、页列表、Outlines、
                            Annotations（后两者只在文档有目录或链接时写）
Doc_0/PublicRes.xml         RGB ColorSpace、字体（FontName/FamilyName/Bold/Italic）
Doc_0/DocumentRes.xml       图片资源（MultiMedia → Res/image_N.png）
Doc_0/Pages/Page_N/Content.xml   Area/PhysicalBox + Layer(Body) + 对象
Doc_0/Annotations/Annotations.xml       有链接时的注释索引（PageID → 分页注释文件）
Doc_0/Annotations/Page_N.xml            该页的链接注解（Annot Type="Link"）
Doc_0/Res/image_N.png
```

- 每页 `PhysicalBox` 用该页的真实纸张尺寸（mm）。
- 标识从 1 开始（`ColorSpace` 也是），`MaxUnitID` 为最大值。
- 相同图片字节只写一次，多页共用同一 `ResourceID`。
- ZIP 由 `filter/source/ofd/ofdpackage.cxx` 内的最小写入器生成（XML 用 deflate，图片存储）。

### 目录（Outlines）与链接注解

两个部件都是**可选**的：没有目录也没有链接时，`Document.xml` 里不出现 `Outlines`/`Annotations`，包里也没有 `Annotations/` 下的任何文件，导出结果与加入这两项能力之前逐字节相同。

- 目录写在 `Document.xml` 的 `Outlines` 里，节点元素是标准里的 `OutlineElem`（`Title` 必选），子节点直接嵌套在父节点内；带目标时节点内写 `<ofd:Actions><ofd:Action Event="CLICK"><ofd:Goto><ofd:Dest PageID="页 ID"/></ofd:Goto></ofd:Action></ofd:Actions>`，没有目标时不写 `Actions`。数据由 `Package::setOutlines()` 提供，是前序树：深度只能逐级增长（跳过层级会被压到“上一项深度 + 1”），标题为空白的项被丢弃——标准要求 `Title` 属性，空标题只能不写节点。
- 链接是页面的注释：`Document.xml` 写 `<ofd:Annotations>Annotations/Annotations.xml</ofd:Annotations>`，索引文件按 `PageID` 指向该页的注释文件，注释文件里每个链接是 `<ofd:Annot Type="Link" Visible="true">`，`Appearance` 的 `Boundary` 是页面坐标（mm）里的可点击矩形，动作是 `URI`（外部地址）或 `Goto`/`Dest`（包内页）。数据由 `Package::addLink(页号, …)` 提供；没有面积、没有目标、指向不存在的页的链接在写包时被丢弃。
- 注释 ID 在 `addLink()` 时从 `MaxUnitID` 的标识空间分配，因此 `Document.xml` 的 `MaxUnitID` 覆盖它们；注释部件参与 `DocID` 的内容摘要。
- 只有 `Appearance` 带 `Boundary` 的注释会被阅读器当成链接区域，`Appearance` 里不画任何东西——链接不改变页面像素（`validation/run-ofd-navigation.sh` 会去掉注释后再渲染一遍，逐页 0.000 % 差异）。

模块侧取数在 `filter/source/ofd/ofdnavigation.cxx`：

| 模块 | 目录 | 链接 | 说明 |
|---|---|---|---|
| Impress / Draw | 每个导出的页一个顶层项，标题取页名（`LinkDisplayName`），指向该页；**导出选区时不写目录**（选区不是文档的页，包内没有可跳的页） | 形状的 `Hyperlink` 属性（`com.sun.star.drawing.Shape::Hyperlink`） | 通过 `XDrawPagesSupplier` 读，不需要版式；隐藏页不导出，页码映射用渲染页号 → 导出页号，后面的项不会因跳过的页而错位；内部链接 `#页名` 按页名解析成 `Goto`，解析不到就不写；形状区域是轴对齐外接框（旋转/剪切按形状中心变换四个角再取包围盒，镜像不改变外接框）；组合形状自身与子形状的超链接都取（组合对象的 `Hyperlink` 让它整块区域可点，子形状各自可点）；**导出选区时只取选区里的形状**，放在输出第 1 页（选区按形状所在页的坐标绘制，所以热区就是该页坐标），内部链接因包内无文档页而丢弃 |
| Writer | 标题树（`OutlineEntry`，按父项重建层级），目标是对应标题所在的页 | 文字超链接、书签链接、交叉引用、文本框/图形里的 URL 字段 | 来自渲染设备的 `PDFExtOutDevData`（见下）；`IsFirstPage` 时 `SwEnhancedPDFExportHelper` 遍历 `getIDocumentOutlineNodesAccess()` + `GotoOutline()`/`GetCharRect()` 生成目录与文档内链接，`IsLastPage` 时补齐 EditEngine（文本框、图形文字）的 URL 字段 |
| Calc | 不取 | 单元格里的 URL 字段 | 电子表格也实现 `XDrawPagesSupplier`（每张表一个 draw page，用于表单控件），所以页/表列表不算目录；页号与区域来自 `PDFExtOutDevData`（`ScModelObj` 的 PDF 链接请求与 drawinglayer 的 URL 字段） |

### PDF 导出数据的接线（N3）

Writer 的标题树、书签、交叉引用和 URL 字段，以及任何带 EditEngine 的模块（Impress/Calc 的文本范围链接），只有排版后才知道页号与矩形。这份数据本来就存在：`SwXTextDocument::render()` 在 `bIsPDFExport` 时（OFD 导出没有传 `IsPrinter`，因此成立）构造 `SwEnhancedPDFExportHelper`，把标题/书签/链接写进**渲染设备上的** `vcl::PDFExtOutDevData`；`drawinglayer` 的 `VclMetafileProcessor2D` 为 `FIELD_TYPE_URL` 调 `CreateLink()`。导出过滤器现在按 PDF 导出的做法挂上这个对象：

- `ofdexport`：渲染前 `pDevice->SetExtOutDevData(pData)`，`SetIsExportBookmarks(true)`（标题树），`SetIsExportNotes(false)`/`SetIsExportTransitionEffects(false)`（PDF 的注释与换页效果在 OFD 里没有对应物）；每页 `SetCurrentPageNumber(输出页序号)`（sd 记录形状点击动作用它，Writer 的记录本来就按输出页序号编号）。只加 `IsFirstPage`/`IsLastPage`，**不加** `HasPDFExtOutDevData`：后者会让 helper 在每一页都跑一遍，PDF 导出自己也不传。渲染结束后先 `SetExtOutDevData(nullptr)` 再销毁对象（设备比它活得久）。
- 备注页那一趟不挂数据：备注页属于第二套页，里面的链接会指向幻灯片页。
- `vcl::PDFExtOutDevData::GetCollectedNavigation()`：只读访问器，返回中立的 `CollectedLink`/`CollectedDest`/`CollectedOutlineItem`（各自的记录 id、页号、`MapMode`、矩形、URL/目标）。记录 id 是 `Create*()` 当时返回的号，按“取号的动作品类”重放一遍即可还原，因此 `SetLinkURL()`/`SetLinkDest()` 能对上自己的链接；未解析的书签（EditEngine 的 `#名称`）不猜页而是留空，消费端丢弃。
- `appendPdfExportNavigation()`（`ofdnavigation.cxx`）做三件事：
  - **页号**：记录里的页号是**输出页集合里的位置**，不是 renderer 序号：`SwEnhancedPDFExportHelper` 按 `PageRange` 的枚举（`CalcOutputPageNum()`）编号，而 Writer 的分页本身不读 `PageRange`（PDF 导出也是自己按范围取页），所以带页范围时两者不同。导出因此维护 `记录页号 → 导出页号` 的映射（`aRecordedPages`，按每趟实际渲染的顺序填充；跳过页得到 -1，目标随之丢弃，不写错页），不拿记录页号当 renderer 下标用。不带页范围时它与 `renderer 序号 → 导出页号` 相同。
  - **坐标**：记录带的 `MapMode` 就是记录当时的单位与原点（Writer 在记录前把原点移到页面左上角），用 `OutputDevice::LogicToLogic(矩形, 记录MapMode, 1/100 mm)` 换算成页面 mm——X 向右、Y 向下，与 OFD 的 `Boundary` 同向，**不需要翻转**（PDF 的 `PDFPage::convertRect()` 之所以翻转，是因为 PDF 用户空间 Y 向上）。换算到 1/100 mm 保留 0.01 mm 精度：`LogicToLogic` 的整毫米目标会让矩形粗糙到 1 mm。
  - **树与去重**：目录按父项重建（深度 = 父项深度 + 1，空白标题丢弃，无有效目标就只写标题）；**空白标题是透明的**：`A → 空白标题 → B` 里 `B` 保留在 `A` 下面（深度 1），不会因为父项没有节点而跳到顶层。外部链接写 `URI`，文档内链接写 `Goto`；**同页同目标的两个区域相互包含时只写大的那个**（小区域是大区域的一部分，保留大的才不丢可点击范围；容差 0.1 mm），区域相同时保留先出现的，与 Impress/Draw 已有的形状链接冲突时形状链接优先（旋转形状的 `Hyperlink` 是外接框、`OnClick` 是未变换矩形，外接框包住矩形，写的是外接框）。**同一链接的目标以最后设置的为准**（`SetLinkURL()` 清掉目标、`SetLinkDest()` 清掉 URL，与 `PDFWriterImpl` 的回放顺序一致；访问器里 `destId >= 0` 时写 `Goto`，目标页不在包里就丢弃）。目录只对文本文档取：演示文稿的幻灯片列表由 `XDrawPagesSupplier` 提供，电子表格的表名列表不是文档目录，取它会给每一份 Calc 导出凭空加一个 `Outlines`。
- 默认输出：设备上挂 `PDFExtOutDevData` 只影响记录，不改变绘制。15 份样张（plain Writer/Calc、表格、图片、装饰线、竖排、RTL、Draw/Impress）在改动前后的 `.ofd` **逐字节相同**；带导航的样张除 `OFD.xml`（`DocID` 参与注释部件摘要）、`Document.xml`（`Outlines`/`Annotations`）与新增的 `Annotations/` 之外，每页 `Content.xml` 也逐字节相同。

阅读端的兼容性：标准只规定 `OutlineElem`，`ofd-engine` 早先只认 `Outline`（且子节点必须包在 `Outlines` 里），因此标准写法的目录在任何生产者生成的包里都被丢弃。引擎已单独修正为两种写法都读（`ofd-engine` 提交 "Read standard OutlineElem outline nodes of an OFD package"，ABI 仍为 1）；使用旧版 `libofd.so` 的阅读端读不到本次导出的目录，链接注解不受影响。

### 文档元数据与 DocID

- `OFD.xml` 的 `DocInfo` 写出文档的 `Title`/`Author`/`Subject`/`Keywords`，再写 `Creator=LoongOffice` 与 `CreatorVersion=26.2`；属性为空（或只有空白）时整个元素不写，不产生空节点。`Creator` 是产品名，永远不是文档作者。
- `Keywords` 按标准（表 4）写成**列表**：`<ofd:Keywords><ofd:Keyword>甲</ofd:Keyword><ofd:Keyword>乙</ofd:Keyword></ofd:Keywords>`。`Package::setKeywords()` 接收关键词数组，逐项 `trim()`、丢空项、不做任何拼接，因此关键词内部的逗号（`["a, b"]`）与两个关键词（`["a", "b"]`）在 XML 与 `DocID` 上都能区分；XML 转义按项独立处理。空列表不写 `<ofd:Keywords>`。
- 元数据取自 `XDocumentPropertiesSupplier`（Title/Author/Subject/Keywords）；Keywords 直接转发 `XDocumentProperties::getKeywords()` 的每一项（**不再**用 `", "` 连接成一个文本节点：连接会把“含逗号的关键词”与“两个关键词”混为一谈，且不符合标准的列表结构）。读取属性抛异常时只记日志，导出照常进行：元数据不影响导出成败。
- `DocID` 是 32 位小写十六进制、无短横线、不写全 0，并且是**合法的 UUID v3**（RFC 4122 的名称型 MD5 UUID）：对固定的 16 字节命名空间 UUID + `DocInfo`（不含 `DocID` 本身）+ `Document.xml` + `PublicRes.xml` + `DocumentRes.xml` + 每页 `Content.xml` + 每张图片（名字与字节哈希）做 MD5，再把版本位（第 7 字节高 4 位 `0x3`）与变体位（第 9 字节 `10xx`）置为 v3/RFC 4122 要求的值。每段数据带长度前缀，避免相邻两段互换字节而摘要不变；ZIP 容器时间戳不参与摘要。
  - 同一文档重复导出得到**相同** `DocID`（`OFD.xml` 逐字节相同），重导出可逐部件比较；随机 UUID 会让每次导出都成为“另一份文档”。
  - 内容或 Title/Author/Subject/Keywords 任一变化都会得到**不同** `DocID`，可以区分同一文档的两个版本。
  - 不用时钟和随机源，导出可复现；MD5 在这里只做 128 位内容扩散，不作为安全原语。
  - 摘要失败或全 0（实际不可达）时回退为常量且仍是合法 v3 UUID 的标识（`00000000000030008000000000000001`），绝不写出全 0 `DocID`。
- 写包路径不复制页面：每页 `Content.xml` 只构造一次，`DocID` 摘要与 ZIP 写入都引用同一个缓冲区（`std::string_view` 列表），`ZipWriter::add()` 立即把 CRC/压缩/数据写进流并只保留中央目录项，因此不再有“全量 `std::vector<std::string>` 副本 + `toBytes()` 副本”。资源字节也继续留在 `Package` 里（不再 `std::move` 走），所以同一个含图 `Package` 可以重复 `store()`，图片字节与 `DocID` 不变。
- `ofd-engine` 的 `ofd_document_metadata()`（`OFD_METADATA_TITLE`=1、`AUTHOR`=2、`SUBJECT`=3、`ABSTRACT`=4、`KEYWORDS`=5、`CREATOR`=6、`CREATOR_VERSION`=7…）能读到这些字段；引擎按 `xmlNodeGetContent()` 取 `Keywords` 的文本，标准列表形式得到的是各 `Keyword` 文本的直接拼接（无分隔符），这是引擎读取侧的待改进点（不在本任务、不影响 ABI 1）。

## 交付语义

导出分阶段执行，任一阶段失败都整体放弃本次导出，**渲染失败不再产生任何目标文件**：

| 阶段（`getFailureStage()`） | 失败条件 |
|---|---|
| `page-count` | `getRendererCount()` 抛异常或页数 ≤ 0 |
| `page-geometry` | `getRenderer()` 抛异常或 `PageSize` 不可用 |
| `page-render` | `render(i)` 抛异常（该页已录制的部分绘制操作被丢弃） |
| `package` | 组包或回读临时包失败（`LO_OFD_FAIL_EXPORT=1` 注入） |
| `cancel` | 渲染中、末页映射后、组包后或交付前收到 `cancel()` |
| `delivery` | 写 `OutputStream` 或替换目标失败 |

`getFailurePage()` 给出 1 基页码，`getFailureMessage()` 给出原始错误文本；同时写 `SAL_WARN` 与 `LO_OFD_DEBUG` 日志。

1. 每页渲染用作用域清理保证 `GDIMetaFile::Stop()`、`VirtualDevice::Pop()` 与进度条 `end()` 一定执行；渲染完成后才映射该页。
2. 包先完整写入临时文件（`Package::store()` 内部再写 `<target>.ofdpartN` 并原子替换临时文件），之后才回读并交付。
3. 提交点（commit point）在最后：`OutputStream`（sfx2 的 `SfxObjectShell::ExportTo` 临时介质）只在包完整时一次性写入，否则**一个字节都不写**；URL 路径用 `osl::File::replace()` 原子替换。已有目标在失败、取消时保持字节不变，新目标不会被创建。
4. `cancel()` 只对本次导出有效：`filter()` 开始时清空取消标志，同一过滤器实例可以在取消后重试；渲染失败、交付失败后同样可以重试。

### 调用方提供的流的交付契约

`OutputStream` 由调用方提供，过滤器无法回滚它：

1. 渲染失败（`page-render`）、取消（`cancel`）、`getRendererCount()`/`getRenderer()` 失败与组包失败（`package`）都发生在提交点之前，此时调用方的流**一个字节都收不到**。
2. 交付阶段先 `writeBytes()` 再 `flush()`/`closeOutput()`。若 `writeBytes()` 已返回而 `flush()` 抛异常，导出返回失败、`getFailureStage()` 为 `delivery`，但**流里可能已经有完整或部分的包**。因此调用方必须在失败时丢弃该次输出（Sfx 的临时介质由 `SfxObjectShell` 丢弃，不会写出目标）。
3. 经 URL 写出时使用 `osl::File::replace()`：包先完整写入临时文件，替换失败时 `delivery` 阶段失败且已有目标内容保持不变。
4. 交付错误消息会说明流可能已收到数据（含 `discard` 字样）并带上原始错误文本。

## 按需编辑会话（OFD 阅读模式）的导出

阅读会话的页面仍是 `OfdPageObject` 预览。导出过滤器在 `getRendererCount()` 里带 `MaterializeDeferredPages = true`，`SdXImpressDocument::getRendererCount/getRenderer` 收到后调用 `OfdFastDocument::PrepareForExport()`：按当前 Draw 页序逐页完成转换（GUI 下带进度条并保持响应），不做 ODG 的导航属性写入。增删页和重排不会阻止导出：用户新增的页按原样输出，被删除的页不再出现，只有仍存在的预览页被物化。因此导出结果中，已修改页用当前 Draw 内容，其余页完整输出；失败时抛 `RuntimeException`，导出不产生目标文件。

## 已知限制

- ~~Writer 不导出目录/书签/超链接~~ 已由 N3 解决：页号与矩形仍然只有排版后才知道，但 Writer 本来就把它写进渲染设备的 `vcl::PDFExtOutDevData`（与 PDF 导出的书签/链接同源），导出过滤器现在读这份数据，见上面「PDF 导出数据的接线」。剩下的是阅读端/语义差异，不是取数缺口：书签名本身在 OFD 里没有对应物（只作为内部链接的目标），目录项也有 `Title` 与页面目标两项。
- **注释不写 `Creator`/`LastModDate`。** 标准把它们列为注释的必选属性，但两者都是产生导出时刻的“新”元数据：写进去会让同一文档的两次导出不再逐字节相同（与 `DocID` 的可复现性冲突），也不代表文档的真实信息。阅读器不依赖它们显示链接。
- **字体不嵌入。** `PublicRes` 只写字体族名，读取端用自己的字体渲染，字形与原文档内嵌字体不同（渲染比较中文字页约 1–5% 像素差异，无文字页 0.0–0.5%）。`FontFile` 需要 VCL 暴露字体文件路径（`PrintFontManager` 目前是 `vcl/inc/unx/` 私有头），留待后续阶段。
- **符号字体里的私用区文字依赖阅读端字体，只有记录侧有字形时才转轮廓。** Writer/Impress 的项目符号是 Unicode 字符，任何阅读端都能显示（`validation/run-ofd-symbol-fallback.sh` 在没有 OpenSymbol 的字体集下渲染也仍然可见）；旧文档的 OpenSymbol 私用区项目符号（`U+F0B7` 等）在当前 OpenSymbol 里没有字形，LibreOffice 自己也画成替代框，导出因此保留 `TextObject`（`text-symbol` 降级），有该字符的符号字体（如 Windows 的 `Symbol`）的阅读端仍能显示，没有的则显示缺字。Wingdings/Symbol 这类记录侧有字形的 run 导出为字形轮廓，不再依赖阅读端字体，代价是这些字符不可选中、也不参与文本搜索。
- 组透明度：对象不重叠时按对象 `Alpha` 写出（与组合成等价）；对象重叠时整组栅格化为一张带 alpha 的图，保证组级合成语义；两种情况都不再产生“按对象近似”的偏差。渐变透明遮罩必须栅格化，会记录 `transparency-gradient` 降级。
- 透明组的坐标映射用组内 `MAPMODE` 表达，原点是整数逻辑单位（1/100 mm 坐标下误差 ≤0.01 mm）。组内**另录制**的 `MAPMODE` 动作按 VCL 重放语义叠加（`GDIMetaFile::Play()` 先建立组映射，之后每条 `MetaMapModeAction::Execute()` 就是一次 `OutputDevice::SetMapMode()`）：
  - `MapUnit::MapRelative`：缩放乘到当前缩放上，当前原点除以该缩放后再加上记录原点，单位不变；组映射仍是基准，记录坐标的单位按该缩放变细/变粗。PUSH/POP 恢复切换前的映射。原点的换算用 64 位整数并采用与 `ImplCalcMapResolution()` 相同的取整，缩放相乘走 `Fraction::MakeFraction()`：原点（页面坐标，最大到 1e6 量级）乘以细分数（图表录制 `15623541/15625000`）的分母会超出 `tools::Fraction` 的 32 位分子，用 `Fraction` 直接除会回绕（1905 → 421），图表文字与网格整体落到页首。无参考 `VirtualDevice` 时图表也是这个录制形态（`S1`）。
  - 绝对单位：替换整个映射，与 VCL 一样丢掉组的缩放，但组缓冲区自己的原点（目标矩形左上角）保留，因此位置仍相对组；设备分辨率相关的单位（`MapPixel`、`MapSysFont`、`MapAppFont`）无法换算，整组回退为栅格化。
  - 无法换算时整组改为重放完整透明动作的局部栅格化，并记录 `transparency-group` 降级。
  - `PUSH`/`POP` 按记录顺序整体恢复映射状态；记录的 `PushFlags` 只决定 VCL 恢复哪些项，这里一律全部恢复。
- 没有首选尺寸或首选单位是像素/相对的组走栅格化，并记录 `transparency-group` 降级。
- Writer 的页眉页脚、分页、空白页与横竖混排来自 `getRenderer()` 的 `PageSize` 和 `IsFirstPage`/`IsLastPage`/`IsSkipEmptyPages` 选项，与 PDF 导出一致；Writer 专有的对象（表单域、批注、链接）仍只输出静态外观。逐页核对（`validation/run-writer-pages-ofd.sh`）：
  - `PhysicalBox` 逐页来自 `SwViewShell::GetPageSize()`，A4 纵向、A4 横向、A5 纵向与 A3 横向混排时每页都是自己的纸张，与 PDF 的 `MediaBox` 差 ≤0.01 mm（`MediaBox` 以 point 存储，本身只有 0.004 mm 精度）；
  - 页眉页脚的首页（`style:header-first`，页面样式每次新起一段时的第一页）、左页（`style:header-left`）与右页变体逐页正确，页脚里的页码字段按**物理页号**计数；位置与 PDF 的差异 ≤0.25 mm；
  - 左右页样式（`style:page-usage="mirrored"`）的镜像页边距生效（右页正文左边距 2.5 cm、左页 2.0 cm）；
  - **空白页的尺寸是下一页的尺寸**，不是它自己页面样式的纸张：`SwViewShell::GetPageSize()` 在 `IsSkipEmptyPages=false` 时对空页取下一页（`pPage->IsEmptyPage()` 分支）。同一份文档用 `IsSkipEmptyPages=false` 导出 PDF 时得到完全相同的页序与纸张（逐页一致），所以这是 Writer 的分页语义而不是导出层差异，不要为它单独改 `filter/source/ofd`；
  - 多栏的栏距/栏间线与分栏符来自 Writer 的绘制（节的栏按节内容高度画栏间线、页面样式的栏按整栏高度画），导出只写图元。
- Impress 的母版与页面背景由 `render()` 的页面重绘给出（与 PDF 导出同一路径），因此效果与本地打印/PDF 一致；演示文稿专有的对象（动画、切换效果、交互）只输出静态外观或完全不输出。
- **备注页只在显式要求时导出**（`ExportNotesPages`，见「演示文稿的备注页」）。缺省导出仍是幻灯片序列；讲义没有对应页，不导出。
- **文本框里的文字超链接** 已随 N3 导出（`drawinglayer` 的 URL 字段进入 `PDFExtOutDevData`）：Impress 文本框里的 URL 字段与 Writer 文本框/图形文字里的链接都有链接注解，一行文字折成多行时每行一个区域（与 PDF 导出一致）。
- **Writer 的链接区域是排版记录，不伪造**：没有对应的排版数据时（例如模块不写 PDF 扩展数据）就没有链接；`#书签名` 这种只有模块自己能解析的目标在无法解析时整条丢弃。
- **Calc 的目录**：表名列表不写进 `Outlines`（会给每份导出凭空加目录）；单元格里的 URL 字段仍然导出链接注解。
- **页面的 `BookmarkURL` 不是可点击链接。** sd 的 `SdPage` 用它表示「链接的幻灯片」（`FileName#BookmarkName`，跨文档链接的数据引用），不是点击动作；点击动作在 Impress 里只存在于形状（`Shape::Hyperlink`），已由形状链接覆盖。
- Calc 的打印选项（`IsSuppressEmptyPages`、`PrintContent`、`PageRange`、`EvenOdd` 等）没有接入 FilterData，输出固定使用 Calc 原生 PDF 导出的缺省值，保证两种格式的页数与页序一致；要改变空白页或页面范围应修改文档的打印区域/页面样式，或用 `Selection` 导出指定范围。
- Calc 与 PDF 导出一样只输出静态页面内容：批注（默认不打印）、超链接、表单控件、数据有效性提示等没有交互语义；图表与嵌入对象按 Calc 的打印结果输出。
- 渐变填充：连续的 `LINEAR`/`AXIAL`/`RADIAL` 渐变（矩形的 `GRADIENT` 与多边形的 `GRADIENTEX`）写成 `PathObject` + `AxialShd`/`RadialShd`（见「映射规则」），其余情况仍走局部栅格化：`ELLIPSE`/`SQUARE`/`RECT`（OFD 没有对应 shading）、`GetSteps()>0`（色带是外观的一部分）、`ARC`/`PIE`/`CHORD`。已知偏差：
  - 录制侧必须把渐变留成一条动作：N3 给渲染设备挂 `PDFExtOutDevData` 后，drawinglayer 会为“PDF 导出更好的着色”把每个渐变**分解成几百条单色多边形**（tdf#150551），那样 OFD 里就只能得到多边形而不是 shading。`PDFExtOutDevData::SetIsDecomposeGradients()` 为这种导出提供关闭开关，OFD 导出在挂数据时把它关掉（默认仍是开，PDF 导出不变）；否则 Draw 的 Fills 页从 3 个 shading 变成 387 条路径。
  - 多边形渐变的 `Clips` 只来自记录的裁剪：VCL 为重放 shading 而录在 `GRADIENTEX` 之后、把 clip 替换成多边形的动作（`ClipAndDrawGradientMetafile()`）随整个 `XGRAD` 序列去掉，不会变成对象的裁剪。因此被掩码/裁剪区挡住的图表墙按记录的裁剪切边（`simple_chart.ods` 的图表区矩形渐变本来就这样写），完全落在裁剪外的多边形不再写出。
  - 半透明渐变若来自 `FLOATTRANSPARENT` 的渐变遮罩，整组仍会栅格化（`transparency-gradient`），因此“径向渐变 + 40 % 透明”这类填充还不是矢量。
  - `LINEAR`/`AXIAL` 忽略 `OfsX`/`OfsY`：VCL 的 `Gradient::GetBoundRect()` 与 `DrawLinearGradientToMetafile()` 在这两种样式里只用矩形中心，偏移由 `Border` 表达；`RADIAL` 的圆心按 `OfsX`/`OfsY` 换算。
  - 半径与轴向在**页面坐标**里换算（先按 map mode 把动作矩形换到页面 1/100 mm，再套用 `Gradient::GetBoundRect()` 的整数公式），因此非等比 map mode 得到的是 VCL 重放时的页面圆/轴向，而不是“逻辑对角线 × X 缩放”。与 VCL 的差别只在设备像素取整：VCL 在重放设备像素网格上取整，导出在 1/100 mm 网格上取整，边缘不超过一个设备像素。
  - VCL 画的是逐条带（`DrawLinearGradientToMetafile()`），shading 是连续插值；`GetSteps()==0` 时条带数等于矩形高度（1/100 mm 坐标下上万条），两者在渲染上看不出差别（`simple_chart.ods` 96/144 dpi 与旧栅格版本的平均差 ≤0.01）。多边形渐变同样是“带 vs 连续”的差异：`simple_chart.ods` 的图表墙在 96 dpi 下与 PDF（它自己分解成带）的平均差 6.17 / 1.18，与 N1 的栅格版完全相同。
  - 阴影、纹理填充、图案遮罩与 `ARC/PIE/CHORD` 仍走局部栅格化（矢量性丢失，但范围受限）。
- 位图填充（`draw:fill="bitmap"`）是 VCL 逐瓦片重放的：Draw/Impress 的一个 75 × 65 mm 位图填充块记录成约 200 个位图动作，导出就得到同样多的 `ImageObject`（资源按内容去重，对象数不变）。像素与 PDF 一致，只是页面 XML 变大；要减少对象数得在录制侧把填充整理成一张图，导出层不做启发式合并。
- 文本装饰：
  - Writer 没有删除线颜色（`SvxCrossedOutItem` 只有样式），ODF 也会丢掉 `style:text-line-through-color`；删除线因此始终用文字颜色，与 Writer 自己的 PDF 一致。
  - 波浪线用三角波折线近似 VCL 的逐像素折线：峰谷高度、线厚、双波浪线的两段位置按录制设备的整数像素计算（`GetWavelineUnderlineSize()` 的回退公式；HarfBuzz 字体的 OpenType 度量未通过 `FontMetric` 暴露，仍用回退公式），水平周期按 1/300 英寸的像素常量取 `2*(峰谷高 + 2 像素)`，与 PDF 的差异在 25% 以内。
  - 着重号、阴影、浮雕都用矢量几何实现，不触发局部栅格化；只有 `GetTextOutlines()` 失败（位图字体）时记录 `text-decoration` / `text-outline` 降级并省略那一副本。
  - Impress 自己的 PDF 导出对空心字不画着重号（drawinglayer 的轮廓图元不带着重号），OFD 按字体属性照常输出，所以这一种情况比同一次导出的 PDF 多着重号；Writer 的 PDF 两种都有。
  - 虚线/点线的几何按 VCL `ImplDrawStraightTextLine()` 的常量换算：点线为“线厚实、线厚空”，虚线 1 mm / 0.5 mm，长虚线 2 mm / 1 mm，点划线、双点划线按同一段序；线厚本身来自字体度量（HarfBuzz 的 OpenType underline 度量或 `ImplInitTextLineSize()` 的回退公式）。这些横向常量与设备分辨率无关（VCL 自己也把它们算成毫米），只有线厚随录制设备的像素变化。
  - 空心字（`IsOutline`）的 run 以前只有字形轮廓；VCL 在 `ImplDrawTextDirect()` 里对空心字同样调用 `ImplDrawTextLines()` 与 `ImplDrawEmphasisMarks()`，所以现在轮廓路径之外也会输出装饰线与着重号，阴影/浮雕的偏移副本则再画一次轮廓（不是填充）。
  - 旋转的 run（Writer 的 `style:text-rotation-angle`、Draw/Impress 的旋转文字）用 `Boundary` + `CTM` 定位：本地盒先按旋转后的包围盒平移，平移量再从页面坐标反旋回本地坐标，因此本地几何仍在 `[0,width]×[0,height]` 内，装饰（页面坐标）与文字（CTM 坐标）落在同一个区域（`DecorationTest::testRotatedTextPlacement`）。
  - 竖排日文（`Font::IsVertical()` + 日文）的下划线按 VCL 的 `Font::IsUnderlineAbove()` 用“上方”度量画在基线以上；竖排 run 的文字改用 `ReadDirection`/`DeltaY` 后，装饰几何仍按记录的字体方向绕基线旋转（列的方向），CJK 竖排的“上划线在右侧”语义没有单独实现。
  - 文字背景（`TEXTFILLCOLOR`）只在显式设置了文字填充色时生成：`SetTextFillColor()` 的颜色动作，或记录字体自带的填充色（Calc/Impress 的字符背景是 EditEngine 的 `EE_CHAR_BKGCOLOR`，落在 `vcl::Font::GetFillColor()` 上，VCL 的 `ImplDrawTextBackground()` 只画不录，所以由 `FONT` 状态补出）。Writer 的字符高亮/底纹走自己的 `DrawRect`，不会重复。
- 图片：
  - 旋转图片在记录侧已经是旋转后的位图（VCL 的 `DrawTransformedBitmapEx()` 在写 metafile 时把像素转好），所以 OFD 里是一张轴对齐的 PNG。90/180/270 度的像素无损；任意角度按源像素分辨率旋转，四周是透明像素，放大到 96 dpi 以上渲染时比原生 PDF（原始图片 + 旋转矩阵）略模糊，这是 VCL 记录的精度上限，不是映射引入的。
  - 只有宽高都大于 1 像素的位图才会被裁剪（`addImage()` 的比例换算需要），1 像素高的图片在裁剪+镜像时保持整幅，实际文档不会出现这种资源。
  - 裁剪边界按 `vcl::Region` 换算，矩形 region 的右/下边是闭区间，裁剪边界因此比 VCL 少一个逻辑单位（1/100 mm 坐标下 0.01 mm）；`ImageMappingTest` 的裁剪用例为此用 0.015 mm 的容差，非裁剪用例是 0.005 mm。
  - **旋转 + 裁剪的图片在录制侧就丢掉了裁剪。** Draw/Impress 把「非 90° 倍数旋转**且**被裁剪」的图形画成一条目标框比可见区更大的位图图元，再用一个**轴对齐**的裁剪区限制可见范围（metafile 的 `MetaClipRegionAction` 只保存矩形），旋转后的裁剪四边形因此退化成它的外接矩形，四角本该被裁掉的内容重新露出来。重放（也就是 OFD 导出，和打印一样）只能忠实执行这条记录：`validation/run-impress-elements-ofd.sh` 里 60 × 45 mm 的同一张图，未裁剪 0.90 %、水平镜像 0.76 %、垂直镜像 0.16 %、90° 旋转 2.05 %、30° 旋转 0.51 %、裁剪 0.12 %、裁剪+镜像 0.22 %，而 15° 旋转 + 四边裁剪的那张是 24.85 %。把录制下来的位图按裁剪区手工重放（居中裁 54.9 % × 63.5 % 再拉伸到可见框）与 OFD 渲染的平均差 3.4/255、与 PDF 渲染差 43.7/255，所以导出层是忠实重放，缺陷在录制侧（`OutputDevice::DrawTransformedBitmapEx()` 与旋转裁剪区的降级），Draw 与 Impress 相同（同一组图在 Draw 下：未裁剪 5.1 %、裁剪+垂直镜像 3.8 %、15° 旋转 + 四边裁剪 24.4 %，见 `validation/run-draw-ofd.sh`），需要单独在 vcl/drawinglayer 修，**不要在 `filter/source/ofd` 里猜裁剪**（记录里没有这个信息）。
- 表格（Writer 的跨页拆行、重复标题行、合并单元格，Calc 的重复标题行与合并单元格）：版式完全来自模块，导出只写每页的图元，页序、行高、拆行位置与 PDF 一致。剩余差异：
  - 单元格文字超出**固定行高**时 Writer 只给该行设裁剪区（`SwSaveClip`/`CLIPREGION`），导出写成文字的 `Clips`；不实现 `Clips` 的阅读器（实测 ofdrw）会把这段文字画到单元格之外，`ofd-engine` 与 PDF 一致。
  - 边框宽度与位置来自模块的像素对齐，录制设备用 720 dpi 参考设备（见「映射规则」）后与 PDF 的差异在 1/720 英寸以内；虚线/点线的节距直接来自记录的 `LineInfo`，与 PDF 相同。
  - 表格里的超链接、书签、脚注引用等只在 Writer 页面上回制的对象照旧只有静态外观（见下一条与 C11 小节）。
- 如果录制侧已经把虚线画成多段几何（而不是一条带 `LineInfo` 的 `LINE`/`POLYLINE`），导出后仍是多个普通描边段而非 `DashPattern`；映射 `DashPattern` 只针对 `LineInfo` 的 `LineStyle::Dash`。
- `LineInfo` 的线帽（`Cap`）已映射，但线接合（`LineInfo::GetLineJoin()`，VCL 默认 `B2DLineJoin::Round`）仍固定写 `Join="Miter"`：改成跟随 `LineInfo` 会让所有普通线条的输出变化，PDF 导出才是按它写 join 的。折线的拐角因此与 PDF 可能差一个斜接/圆角，需要单独评估。
- 填充规则按非零环绕输出（OFD 默认），显式的 even-odd 空心形状可能表现为实心。
- 链接、批注、表单域、动画不导出（仅静态页面内容）。
- `TextCode` 的 `DeltaX` 逐字符写出，连字/字距调整（kashida）不单独表达。
- 竖排/RTL：
  - 竖排 run 按字形方向拆成多个 `TextObject`（直立的 CJK 一段、旋转的拉丁/数字一段），因为 `CharDirection` 是对象级属性；因此一个竖排 run 在阅读端是 1–2 个对象。`Tu`/`Tr` 字符（带竖排替换字形的标点）按 Unicode 竖排方向属性判定，没有查询字体的 `vert`/`vrt2` 覆盖：字体缺少竖排替换字形时方向仍与 VCL 一致（VCL 那时也退回横排字形）。
  - 直到 90°/270° 的字体方向才按竖排处理；`Font::IsVertical()` 但没有方向（不是录制侧的竖排）仍按横排导出。
  - RTL run 每个字符一个 `TextCode`（绝对 `X`），XML 因此比单个 `TextCode` 长；阅读器若忽略 `ReadDirection`，看到的仍是正确的视觉顺序（字符已按逻辑序给出且位置逐字给出）。
  - Calc 的竖排（堆叠）单元格在录制时**没有任何方向信息**：每个字符是一个独立的 `TEXTARRAY` 动作，字体 `vertical=0`、`orientation=0`。导出因此保留记录的逐字位置（每字一个 `TextObject`），视觉上与 PDF 一致，但 OFD 里不是竖排文本对象，文本提取是按字符的。
  - 阿拉伯文等连写文字的字形连接由阅读端完成：`ofd-engine` 目前逐字符取字形，因此 RTL 样张渲染为孤立字形（顺序与位置正确）。这是阅读端限制，导出侧的字符顺序与位置与 PDF 一致。

## 测试与验证入口

```sh
# 文本映射（字号/DeltaX/连字/字符缩放/字体名/符号字体）
#   TextMappingTest         Writer twip 字号与 advance、连字簇、组合标记、
#                           真实字体度量下的 ffi（TEXTARRAY 与度量回退）、
#                           分解韩文/emoji 肤色修饰符/组合重音的字素簇 advance、
#                           段首 0 advance 不补宽度、
#                           字符缩放 HScale（50 % 与 100 %）、普通文本不写 HScale、
#                           无族名字体的回退（拉丁 / CJK）、正常族名不被替换且不重复登记、
#                           符号字体私用区 run 只有一种表示（文本或轮廓）、普通字体的私用区文字不转轮廓、
#                           竖排 run 的 ReadDirection/DeltaY/CharDirection（CJK 直立、拉丁旋转、混排拆对象）、
#                           旋转文本仍用 CTM、旋转 run 的本地盒与基线、
#                           RTL run 的 ReadDirection=180 与逻辑序及非负 advance、
#                           RTL 段落里的拉丁 run 不变、普通横排不写方向属性
#   OfdPackageTest          ...、无名/空名字体写成通用族、只登记一次
make CppunitTest_filter_ofd

# 竖排与 RTL 端到端：Writer 竖排页 / Impress 竖排文本框 / Calc 堆叠与旋转单元格 / RTL 段落
# 样张（validation/make-vertical-samples.py）→ OFD + 原生 PDF，检查 ReadDirection/CharDirection/DeltaY
# 与 RTL 的字符顺序与位置（validation/check-ofd-vertical.py），并在 96 dpi 下用 ofd-engine 与 poppler
# 逐页比较
#   PROGRAM=<build tree>/instdir/program OFD_ENGINE=<ofd-engine build> \
#       validation/run-ofd-vertical.sh /tmp/vert-accept

# 字体与符号项目符号端到端：Writer/Impress 样张（validation/make-symbol-samples.py）
# → OFD + 原生 PDF，检查 PublicRes 无空 FontName、普通族名未被替换、符号 run 的表示方式、
# 页数与 PDF 一致（validation/check-ofd-fonts.py），并在 96 dpi 下用 ofd-engine 与 poppler
# 比较；READER_FONTCONFIG 指定一套没有 OpenSymbol/Symbol/Wingdings 的字体配置时，
# 再渲染一次，确认项目符号仍在
#   PROGRAM=<build tree>/instdir/program READER_FONTCONFIG=/tmp/no-symbol.conf \
#       validation/run-ofd-symbol-fallback.sh /tmp/symbol-accept

# 文本装饰（下划线/删除线/上划线/着重号/阴影/浮雕）
#   DecorationTest          Writer twip 页面下的单/双/点线/虚线/波浪线、颜色、
#                           TEXTLINE 动作、逐词模式、着重号、阴影、浮雕、文字背景、旋转、
#                           空心字的装饰线/着重号/文字背景、竖排日文的上方下划线、
#                           代理对的逐词下划线与着重号、STRETCHTEXT/显式 DX 下的阴影与浮雕副本、
#                           720 dpi 的 2 pt 双波浪线、下置圆片着重号与单/双下划线、
#                           空心字 90° 的单下划线与上划线、
#                           旋转 run 的 Boundary/CTM 与装饰位置一致、
#                           720 dpi 录制设备下的 6 pt 双线间距（≥5 px = 0.176 mm）、
#                           14 pt 单/粗/点线的线厚与偏移、96 dpi 的每像素最少间距、
#                           无分辨率时的历史毫米值
make CppunitTest_filter_ofd

# 三组件端到端：Writer/Calc/Impress 样张（validation/make-decoration-samples.py）
# → OFD + 原生 PDF，检查每个装饰对应的 PathObject（线型/颜色/位置/条数、6 pt 双线
# 的间距）与页数，并在 96/144 dpi 下用 ofd-engine 与 poppler 渲染比较
# （尺寸差 1 px 时取公共区域）
#   PROGRAM=<build tree>/instdir/program  使用另一棵构建树的 soffice
validation/run-ofd-decorations.sh /tmp/decor-accept

# 图片映射（旋转/裁剪/翻转）
#   ImageMappingTest        无裁剪镜像、垂直/双轴镜像（Boundary/CTM 精确）、
#                           镜像+clip 的裁剪方向（含 3/8 非整数裁剪）、
#                           普通图片+clip、BMP*SCALEPART 负目标宽高、
#                           源矩形超出位图时按 VCL 设备像素重算目标框
#                           （x=-1/宽 2 px、另一轴越界、镜像、alpha），
#                           记录 map mode 的 origin、
#                           旋转（VCL 预旋转成位图，OFD 不再旋转对象）、旋转+clip、
#                           镜像+裁剪后的 alpha 通道
make CppunitTest_filter_ofd

# 三组件端到端：Draw/Impress/Writer 样张（validation/make-image-samples.py，
# 标记图有四个色块和一个不对称的 "F"，另有一张带 alpha 的图片）
# → OFD + 原生 PDF，检查每个 ImageObject 的 Boundary/CTM/资源尺寸
# （validation/check-ofd-images.py），并在 96 dpi 下用 ofd-engine 与 poppler 比较
#   PROGRAM=<build tree>/instdir/program DIFF_LIMIT=3.0 \
#       validation/run-ofd-images.sh /tmp/image-accept

# Draw 共通图元回归（D1）
#   TextMappingTest          RTL run 的起点约定：Writer 从行尾记录（左移一个 run
#                            宽度）与 EditEngine/drawinglayer 从 run 左端记录（不左移，
#                            TextOriginLeft）各自得到正确的 Boundary
#   DecorationTest / ImageMappingTest  与其它模块共用，见上
make CppunitTest_filter_ofd

# Draw 端到端：三份 Draw 样张 → OFD + 原生 PDF
#   装饰  validation/make-decoration-samples.py draw（下划线/删除线/上划线/
#         着重号/阴影/浮雕/空心字，22 个用例，check-ofd-decorations.py；6 pt 双下划线
#         是 Writer 专有的用例）、
#   图元  validation/make-draw-samples.py（字符缩放 100/50/150/58 %、字符背景、
#         实线/发丝线/点线/虚线/点划线/双点划线/粗线、线性/放射/轴向渐变
#         （连续渐变是 PathObject + AxialShd/RadialShd）、网纹/位图填充
#         （仍栅格化）、40 % 透明的填充、竖排与 RTL、第 5 页的非矩形渐变
#         （三角形/星形多边形与椭圆的连续渐变是带 Even-Odd 的 PathObject），
#         check-draw-ofd.py 与 check-ofd-vertical.py 的 draw-vertical/draw-rtl）、
#   图片  validation/make-image-samples.py（镜像/裁剪/旋转/旋转+裁剪）
# 每页再在 96/144 dpi 下用 ofd-engine 与 poppler 逐页比较（差异上限 3 %）
#   PROGRAM=<build tree>/instdir/program DIFF_LIMIT=3.0 \
#       validation/run-draw-ofd.sh /tmp/draw-accept

# 目录与链接（C11）
#   OfdPackageTest          目录的嵌套结构与转义、无目标项不写 Actions、跳过层级被压平、
#                           空白标题被丢弃、页 ID 引用、默认不写 Outlines/Annotations、
#                           链接注解的索引/分页文件/Boundary/URI 转义/Goto 页 ID、
#                           零面积与未知页的链接被丢弃、注释 ID 计入 MaxUnitID、
#                           目录参与 DocID
make CppunitTest_filter_ofd

#   PdfNavigationTest         PDF 导出数据 → 目录/链接：按父项重建的层级、空白标题丢弃
#                           （且不把它的子项挤出树：A → 空白标题 → B 时 B 仍在 A 下面）、
#                           无目标项只写标题、目标页被跳过时丢目标、记录页号（输出页集合里
#                           的位置，不是 renderer 下标）到导出页号的映射、
#                           记录 MapMode 的单位与原点换算成页面 mm（Y 不翻转）、
#                           URI 与 Goto、无目标/零面积的链接丢弃、重复链接只留一个、
#                           形状链接优先于同一区域的记录链接、共享 id 序列（备注/命名目标/
#                           注册目标的 Create*）不影响链接的目标、未解析的 EditEngine 书签
#                           不猜页、目录可选（电子表格只取链接）
make CppunitTest_filter_ofd
make CppunitTest_vcl_pdfexport

# Impress/Writer 端到端：样张（validation/make-navigation-samples.py：四个幻灯片名 + 隐藏页、
# 外部超链接、含内嵌链接的 15° 旋转框、带两个 URL 字段的文本框、每个幻灯片一页备注；
# Writer 的三级标题 + 书签 + 目录 + 外部/内部文字链接 + 交叉引用 + 第二页文本框里的两个
# URL 字段；另有 writer-plain / calc-plain 两份无导航内容的样张）
# → OFD + 原生 PDF，检查 Outlines/注解部件（validation/check-ofd-navigation.py）、
# 用 ofd-engine 的 C API 核对 outline 数量/标题/depth/parent/page_index 与 link 的 kind/页/Area、
# 与 PDF 的 /Outlines 树和链接区域逐项比较（validation/compare-ofd-navigation-pdf.py，
# 2 px 容差；旋转形状的外接框比 PDF 的矩形大，报告里会写出差值），
# 96 dpi 下与 PDF 逐页比较，并去掉注解后再渲染一次（必须 0.000 % 差异）；
# 无导航内容的样张必须没有 Outlines/Annotations；
# 同一份样张再用 ExportNotesPages / ExportOnlyNotesPages 导出两次，
# 检查页数、页序、纸张与目录/链接（validation/check-impress-notes-ofd.py）并与同选项 PDF 比较
#   PROGRAM=<build tree>/instdir/program OFD_ENGINE=<ofd-engine build> \
#       validation/run-ofd-navigation.sh /tmp/nav-accept

# 包写入、渲染失败/取消的回归、透明组映射、渐变/图案/遮罩降级范围
#   OfdPackageTest          页尺寸、资源复用、原子写入、失败保留目标
#   ExportFilterTest        渲染失败终止导出、取消的三个时机、取消后重试、流交付
#                           （flush/writeBytes 抛异常的流、失败后重试、交付失败保留目标）、
#                           逐页纸张尺寸（PerPageSize）与 IsSkipEmptyPages=false、
#                           每页的 IsFirstPage/IsLastPage、逐页 PhysicalBox、
#                           Calc 打印选项的透传（默认不传时一个也不加、PrintContent/PrintRange/
#                           PageRange/EvenOdd/SinglePageSheets/IsOnlySelectedSheets/
#                           IsSuppressEmptyPages/View 的名称与类型、PageRange 自动补 PrintRange=1、
#                           类型不符的选项被丢弃、缺省仍然只有 RenderDevice 等固定选项；
#                           文本文档的 PageRange 选页（单页/不连续范围的页序与逐页纸张、
#                           输出页而不是文档页的 IsFirstPage/IsLastPage、记录的导航页号跟随
#                           输出页序号、选不到页时以 page-count 失败且不产生目标、
#                           Calc 的 PageRange 不在过滤器里二次选页）、
#                           备注页（幻灯片在前备注页在后及各自纸张、只导备注页、隐藏页的备注页
#                           跳过、非演示文稿不因此多导一遍、命令行 FilterOptions JSON）
#   RasterFallbackTest      HATCH/MASK* 的 ImageObject Boundary 等于动作几何
#                           （不是整页/整个 clip）、原尺寸 MASK 按记录 DPI 重放
#                           （降级缓冲区与重放尺寸一致、角部内容保留）、
#                           MASKSCALE 的可见内容、重放使用记录 map mode 的 origin
#                           （图表内部坐标），以及离散渐变（Steps>0）、
#                           ELLIPTICAL/RECT 样式、多边形渐变的这些样式仍栅格化
#   VectorGradientTest      连续矩形渐变是 PathObject + AxialShd/RadialShd：
#                           LINEAR 四个方向（0/90/180/270）的起终点、AXIAL 的
#                           镜像 3 个 stop、RADIAL 的圆心/半径、OfsX/OfsY、
#                           Border 变成 stop offset、Intensity 折算颜色、
#                           记录 map mode 的 origin、非等比 map mode 下按页面
#                           矩形求半径与轴向（10×10 mm 横向拉伸到 20×10 mm）、
#                           透明组按裁剪后的可见范围判定重叠（被裁开的两个对象
#                           保持矢量，真正重叠时才整组栅格化）、按 clip 裁剪
#                           范围、完全被裁剪时降级、透明组内的渐变保留 Alpha
#   VectorGradientExTest    连续多边形渐变是带 Rule="Even-Odd" 的 PathObject +
#                           AxialShd/RadialShd：三角形的几何/包围盒/轴、星形
#                           保留全部 10 个顶点、带孔多边形保留两个子路径与
#                           奇偶规则、AXIAL 镜像 3 个 stop、RADIAL 的圆心/半径、
#                           动作后面的重复矩形渐变被丢弃（只有 1 个对象、无
#                           ImageObject）、状态 clip 不切多边形（含完全在 clip
#                           外的多边形）、记录 map mode 的 origin、透明组内的
#                           多边形渐变保留 Alpha
#   TransparencyTest        均匀遮罩（矢量/组合成）、按内层首选尺寸/原点缩放平移后的
#                           位置尺寸（以 VCL 重放为参考）、组内相对/绝对 MAPMODE 切换
#                           与 PUSH/POP 恢复（切换前后的图形范围按 VCL 重放核对）、
#                           组缓冲区与页面裁剪的交集、渐变遮罩方向、偏移与裁剪
make CppunitTest_filter_ofd

# 预览页物化 + 每页纸张尺寸（新增 testExportMaterializesDeferredPages）
make CppunitTest_sd_ofd_edit_test

# 端到端：OFD → ODG → OFD，结构、逐页 PhysicalBox、渲染比较
validation/run-ofd-export-acceptance.sh /path/in.ofd /tmp/accept

# Writer 端到端：命令行导出 + 原生 PDF 作为版式参考，逐页比对页数/纸张尺寸，
# 并核对页眉页脚、跨页表格行号连续性、图片/路径对象与渲染差异
validation/make-writer-mixed.py /tmp/writer-mixed.fodt
soffice --headless --convert-to odt --outdir /tmp /tmp/writer-mixed.fodt
validation/run-writer-ofd-export.sh /tmp/writer-mixed.odt /tmp/writer-accept

# 边框线型（C2）：LineInfo 的线宽/虚线节距/线帽，twip 页面下的点线/虚线/长虚线/
# 点划线/双点划线，1/100 mm 录制下的整数段（0.4/1.4/0.2 mm）与小数段
# （0.4/0.45 逻辑单位 = 0.004/0.0045 mm，不先取整）、实线与虚线的
# Butt/Round/Square 线帽（LINE 与 POLYLINE 两条路径）
#   DashMappingTest
make CppunitTest_filter_ofd

# Writer 复杂表格（W1）：跨页拆行 + 重复标题行、横向/纵向合并单元格（含 2x2 块）、
# 0.01/0.02/0.03/0.04/0.09/0.12 cm 的实线/虚线/点线/双线/逐边混合边框、
# 固定行高下的单元格文字裁剪与超长单词、嵌套表格、12 列大表格、行内跨页拆行
#   样张 validation/make-writer-table.py → OFD + 原生 PDF，检查页数与纸张、对象是否越界、
#   行号连续性与重复标题行、合并单元格只画一次、每种线型的线宽与虚线节距（2.82/0.88 mm、
#   0.18/0.35 mm）、单元格文字的 Clips；再在 96 dpi 下用 ofd-engine 与 poppler 逐页比对
#   （只允许一像素的取整/抗锯齿差异）
#   PROGRAM=<build tree>/instdir/program OFD_ENGINE=<ofd-engine build> \
#       validation/run-writer-table-ofd.sh /tmp/writer-table-accept

# Writer 页面结构（W2）：页眉页脚的首页/左页/右页变体、左右页样式（镜像页边距）、
# 多栏（节的栏 + 页面样式的栏，含分栏符与栏间线）、分节（A4 纵向/A4 横向/A5/A3 横向的
# 纸张、方向与页边距切换）、混合纸张尺寸与横竖混排、右页起的页面样式让 Writer 插入的
# 空白页（`IsSkipEmptyPages=false` 保留，默认 PDF 导出会跳过）
#   样张 validation/make-writer-pages.py → OFD + 原生 PDF，逐页比较页数/页序/PhysicalBox/
#   页眉页脚文字与位置/页脚页码/正文左边距/两栏的栏距、分栏符与栏间线，并检查空白页没有
#   任何对象（validation/check-writer-pages-ofd.py）；再在 96 dpi 下用 ofd-engine 与
#   poppler 逐页比对（空页只在 OFD 里，比对时跳过）
#   PROGRAM=<build tree>/instdir/program OFD_ENGINE=<ofd-engine build> \
#       validation/run-writer-pages-ofd.sh /tmp/writer-pages-accept

# UNO 入口：Writer 的 storeToURL(writer_ofd_export) 与「文件 → 导出」槽，
# Draw 阅读会话导出与按需编辑会话导出（10 页齐全、编辑内容保留、第 9 页空心字仍为轮廓）
validation/run-ofd-uno-acceptance.sh /tmp/uno "/path/10页.ofd" /tmp/writer-mixed.odt

# Impress 端到端：命令行导出 + storeToURL（含 ExportHiddenSlides）+ 原生 PDF 参考，
# 逐页比对页数、页序（SLIDE-<n> 标记）、PhysicalBox 与渲染差异；样本含三个母版、
# 页面级背景、隐藏页、逐页不同纸张尺寸、文字/矢量/渐变/图片，备注页必须不出现
validation/run-impress-ofd-acceptance.sh /tmp/impress-accept
# 同一份 UNO 侧入口（过滤器列表、storeToURL、.uno:ExportTo）单独运行
validation/make-impress-sample.py <uno-port> /tmp/sample.odp
validation/impress-ofd-acceptance.py <uno-port> /tmp /tmp/sample.odp
validation/check-impress-ofd.py /tmp/sample.ofd /tmp/sample.pdf /tmp/check \
    --manifest /tmp/sample.odp.json

# Impress 元素验收（I1）：母版与页面级背景（含母版背景对象）、竖排文本框（CJK、中英混排、
# 竖排项目符号）、四种项目符号来源（大纲编号的 OpenSymbol 私用区、旧式 Symbol U+F0xx、
# Wingdings、没有字形的 OpenSymbol 私用区）、普通/镜像/90°/任意角旋转/裁剪/裁剪+镜像图片、
# 表格（合并表头）与内嵌柱状图
#   样张 validation/make-impress-elements.py（手写 ODP 包，含 Object 1 图表，不需要 office 实例）
#   → OFD 两次 + 原生 PDF，检查对象结构（check-impress-ofd.py --elements：背景填色与母版背景对象、
#   竖排的 ReadDirection/CharDirection/DeltaY 与字符顺序、项目符号的文本/轮廓归属、每张图片的
#   Boundary/CTM、表格单元格与边框、图表文字），再逐页 96 dpi 比较渲染差异并单独比较每张图片区域
#   PROGRAM=<build tree>/instdir/program OFD_ENGINE=<ofd-engine build> \
#       validation/run-impress-elements-ofd.sh /tmp/impress-elements-accept

# Impress 真实菜单验收：本轮构建 + 独立用户配置 + Xvfb 交互会话（VCL 后端 gen），
# 用 xdotool 点击「文件 → 导出」，在对话框的文件类型里输入 ofd 选中
# 「OFD - Open Fixed-layout Document (LoongOffice)」并保存，逐步截图
validation/run-impress-gui-export.sh /tmp/impress-accept/sample.odp /tmp/impress-gui 97

# Calc 端到端：命令行导出两次 + storeToURL（含 FilterData、隐藏表 Selection）+ 原生 PDF 参考，
# 逐页比对页数/页序/PhysicalBox/页样式/页脚页码/表格行/重复标题行与列/合并单元格/图片/中文/合计；
# 命令行产物逐页渲染比较；隐藏表带打印区域时与 PDF 一致（13 页，含隐藏表页）
# 打印选项（S2）：页范围 2-3、每表一页（含隐藏表）、奇数页、选中单元格（PrintContent=2）、
# 选中工作表（PrintContent=1 + View=控制器）、可见表的打印区域，分别与 PDF 同 FilterData 的
# 导出或默认 PDF 的对应页逐页比较（页数/纸张/页内容，页范围那组还比较渲染差异）
validation/run-calc-ofd-acceptance.sh /tmp/calc-accept

# Calc 真实菜单验收：本轮构建 + 独立用户配置 + Xvfb 交互会话（VCL 后端 gen），
# 点「文件 → 导出」，在文件类型里输入 ofd 选中
#   OFD - Open Fixed-layout Document (LoongOffice) 并保存，逐步截图
validation/run-calc-gui-export.sh /tmp/calc-accept/sample.ods /tmp/calc-gui 98

# Calc 图表/条件格式端到端（S1）：样张（validation/make-calc-charts-sample.py：柱状图/
# 折线图/饼图，含标题、图例、坐标轴标题与网格线；渐变/图案/40% 透明填充的四个图形；
# 数据条/色阶/图标集；旋转与斜体单元格）→ 命令行 OFD（导出两次逐字节相同）+ 原生 PDF
# 参考，检查页数/纸张、图表与条件格式文字（标题/图例/类目/轴标题）、图表文字必须在图表
# 框内且不在页眉带、FILLS 页的线性渐变是 AxialShd、图案填充是降级图像、40 % 图形有
# Alpha，且这三项都绑定到各自标签所在的 7 × 3.6 cm 目标行（同页别处的 shading/图像
# 不能顶替；可用 validation/test-calc-charts-fills.py 自测），没有占半页的降级大图，
# 再在 96 dpi 下用 ofd-engine 与 poppler 逐页比较
#   PROGRAM=<build tree>/instdir/program OFD_ENGINE=<ofd-engine build> \
#       validation/run-calc-charts-ofd.sh /tmp/calc-charts-accept
# 两个 Calc 入口都用 PROGRAM 指定的构建（该目录缺 soffice/soffice.bin 时直接失败，不回退到别的构建），
# run-calc-charts-ofd.sh 的渲染器按 OFD_ENGINE 或 OFD_RENDER 取 ofd-render（SKIP_RENDER=1 只做结构检查）；
# 每组对照都要求本轮写出的 OFD 与参考 PDF 都存在，缺任一文件即失败而不再静默跳过，
# 过程与日志记在 <work-dir>/report.txt；这里的行为可用 validation/test-ofd-acceptance-guards.sh
# 自测（不需要构建与网络）。

# 独立阅读器（ofdrw）读取与渲染
validation/ofdcheck/run.sh inspect /tmp/accept/cli/in.ofd
validation/ofdcheck/run.sh text    /tmp/accept/cli/in.ofd 4
validation/ofdcheck/run.sh render  /tmp/accept/cli/in.ofd 4 96 /tmp/page5.png

# Writer 真实菜单验收：本轮构建 + 独立用户配置 + 可交互会话（Xvfb、VCL 后端 gen），
# 用 xdotool 点击「文件 → 导出」，在对话框里选 OFD 过滤器并保存，逐步截图；
# 结果用下面的 check-writer-ofd.py 与原生 PDF 对照（页数、逐页方向/尺寸、页眉页脚、表格行）
validation/run-writer-gui-export.sh /path/writer-mixed.odt /tmp/gui-accept 60
validation/check-writer-ofd.py /tmp/gui-accept/gui/writer-gui.ofd /tmp/pdf/writer-mixed.pdf 60

# WSLg 会话里 UNO 侧 queryDispatch() 对所有 Sfx 槽（.uno:ExportTo/.uno:Save/.uno:Print）
# 都返回空，用下面的脚本记录现场；菜单本身可点，GUI 验收因此走上面的真实菜单路径
validation/run-dispatch-probe.sh /path/doc.odt /tmp/probe [port]

# 导出对话框过滤器列表
validation/check-export-filters.py <uno-port>

# 混合纸张尺寸样本（每页一个 master page + page layout）
validation/make-mixed-odg.py in.odg mixed.odg 210:297 148:210 297:210

# 透明样本（均匀、重叠组、渐变遮罩、偏移+裁剪）
validation/make-transparency-odg.py transparency.fodg
```

`LO_OFD_DEBUG=1` 打印导出阶段与逐页统计；`LO_OFD_FAIL_EXPORT=1` 注入一次写出失败用于验证目标文件保留。
