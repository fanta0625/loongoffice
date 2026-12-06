# 原生 OFD 导出

本文说明 LoongOffice 的 OFD 导出链路：分页接口、绘制操作到 OFD 图元的映射、包写入与交付语义、已知限制和验证入口。第一阶段接入 Draw，分页与写入部分与模块无关。

## 入口

| 场景 | 过滤器 | 代码 |
|---|---|---|
| 导出（GUI 文件 → 导出、命令行） | `draw_ofd_export` | `filter/source/ofd/ofdexport.cxx`，服务 `com.sun.star.document.OFDFilter` |
| 绘制操作映射 | — | `filter/source/ofd/metafilemapper.cxx` |
| 包写入（OFD.xml、文档/页面 XML、资源） | — | `filter/source/ofd/ofdpackage.cxx`，接口 `include/filter/ofd/OfdPackage.hxx` |
| 预览页物化 | — | `sd::OfdFastDocument::PrepareForExport()`（`sd/source/filter/ofd/sdofdedit.cxx`） |

过滤器在 `filter/source/config/fragments/filters/draw_ofd_export.xcu` 注册：

- Type：`ofd_NativeReading`（与 OFD 类型关联，扩展名 `.ofd`，不新增类型以免影响类型探测）
- Flags：`EXPORT ALIEN 3RDPARTYFILTER`（`3RDPARTYFILTER` 即 `SfxFilterFlags::STARONEFILTER`，`SfxObjectShell::SaveTo_Impl` 因此走 `ExportTo` 调用本过滤器）
- UIName：`OFD - Open Fixed-layout Document (LoongOffice)`
- FilterService：`com.sun.star.document.OFDFilter`

命令行：

```sh
soffice --headless --convert-to 'ofd:draw_ofd_export' --outdir out doc.odg
```

GUI：Draw 的「文件 → 导出」列表里出现上面 UIName 的条目。`validation/check-export-filters.py` 会把 `DrawingDocument` 的导出过滤器打印出来用于核对。

## 分页与绘制操作

与 `filter/source/pdf/pdfexport.cxx` 相同的 `com.sun.star.view.XRenderable` 链路：

1. `getRendererCount()` 取页数（每页一个 renderer）。
2. `getRenderer(i)` 取该页的 `PageSize`（1/100 mm）。sd 现在返回**该页自身**的纸张尺寸，混合纸张尺寸的文档因此逐页正确（`SdXImpressDocument::getRenderer`）。
3. 通过 `RenderDevice` 传入一个 `VirtualDevice`，在其上 `GDIMetaFile::Record()` 后再 `render(i)`。模块实际绘制到该设备，`VclMetafileProcessor2D` 把 drawinglayer 图元记录为 VCL metafile 动作，单位跟随 `SdXImpressDocument::render` 设置的 `MapUnit::Map100thMM`。
4. 逐页把 metafile 动作映射为 OFD 对象，交给 `filter::ofd::Package`。

因此任何实现了 `XRenderable` 的模块都能复用这条链路（Writer/Impress/Calc 后续接入只需注册各自的过滤器条目）。

## 映射规则

单位：页面毫米，原点左上，Y 向下。对象用 `Boundary`（页面坐标的轴对齐外接矩形）+ `CTM` 定位：`page = Boundary.topLeft + CTM * local`。

| 绘制操作（VCL metafile） | OFD 元素 | 说明 |
|---|---|---|
| `TEXTARRAY` / `TEXT` / `STRETCHTEXT` | `TextObject` | `Size` 为字体高度（mm），`DeltaX` 写逐字宽度（由记录的 dx 数组得到，缺少时用同字体度量），`Weight`/`Italic`、`FillColor`/`StrokeColor` | 
| 字体为轮廓（`Font::IsOutline`，Draw 的「空心字」） | `PathObject` | 用 `OutputDevice::GetTextOutlines()` 取字形轮廓，只描边不填充，字腔保留为轮廓内环 |
| `POLYLINE` / `POLYGON` / `POLYPOLYGON` / `RECT` / `ROUNDRECT` / `ELLIPSE` / `LINE` | `PathObject` | 贝塞尔段写 `B`，闭合写 `C`；线宽 0 视为 hairline |
| `BMPSCALE` / `BMPEXSCALE` / `BMPSCALEPART` / `BMPEXSCALEPART` / `BMP` / `BMPEX` | `ImageObject` | 图片按 PNG 写入资源；`CTM` 为单位方块到目标框的缩放；交集裁剪先按裁剪区裁切位图再定位 |
| `WALLPAPER`（纯色） | `PathObject` | 页面底色 |
| `CLIPREGION` / `ISECTRECTCLIPREGION` / `ISECTREGIONCLIPREGION` / `MOVECLIPREGION` | `Clips` | 裁剪在页面坐标维护，写对象时反变换到对象局部坐标；覆盖整个对象或整页的裁剪不写出 |
| `Transparent`（单多边形 + 百分比） | `PathObject` + `Alpha` | 透明度可表达 |
| `FLOATTRANSPARENT` + 均匀颜色 | 子对象 + `Alpha` | 组透明度按对象透明度近似（组内多对象时记录降级） |
| `GRADIENT` / `GRADIENTEX` / `HATCH` / `MASK*` / `EPS` / `ARC` / `PIE` / `CHORD` / 非均匀透明组 | 局部栅格化 `ImageObject` | 只把受影响区域在 300 dpi（上限 2048×2048 像素）栅格化，不影响页面其余部分 |
| `COMMENT` / `TEXTLINECOLOR` / `TEXTALIGN` / `LAYOUTMODE` / `TEXTLANGUAGE` / `REFPOINT` / `PIXEL` / `POINT` | 忽略 | 无 OFD 对应或仅为设备状态 |

对象顺序即记录顺序，图层顺序因此与页面绘制顺序一致。

降级通过 `Package::addWarning()` 记录（页码、种类、原因），每种降级每页只记一次；`LO_OFD_DEBUG=1` 时同时把每页的动作直方图与降级种类写到 stderr。`ofd-engine` 的 `warnings` 也可以验证读取端是否遇到不支持内容。

## 包结构

```
OFD.xml
Doc_0/Document.xml          MaxUnitID、PageArea、PublicRes、DocumentRes、页列表
Doc_0/PublicRes.xml         RGB ColorSpace、字体（FontName/FamilyName/Bold/Italic）
Doc_0/DocumentRes.xml       图片资源（MultiMedia → Res/image_N.png）
Doc_0/Pages/Page_N/Content.xml   Area/PhysicalBox + Layer(Body) + 对象
Doc_0/Res/image_N.png
```

- 每页 `PhysicalBox` 用该页的真实纸张尺寸（mm）。
- 标识从 1 开始（`ColorSpace` 也是），`MaxUnitID` 为最大值。
- 相同图片字节只写一次，多页共用同一 `ResourceID`。
- ZIP 由 `filter/source/ofd/ofdpackage.cxx` 内的最小写入器生成（XML 用 deflate，图片存储）。

## 交付语义

1. 包先完整写入目标目录下的临时文件 `<target>.ofdpartN`。
2. 成功后用 `osl::File::replace()` 原子替换目标；失败或取消时删除临时文件，目标保持原样。
3. 有 `OutputStream`（sfx2 的 `SfxObjectShell::ExportTo` 路径）时，把已完成的包写入该流，由 sfx2 在无错误时提交临时介质；失败时把**原有目标内容**写回该流，文件内容不被破坏（`LO_OFD_FAIL_EXPORT=1` 用于验证这一点）。

## 按需编辑会话（OFD 阅读模式）的导出

阅读会话的页面仍是 `OfdPageObject` 预览。导出过滤器在 `getRendererCount()` 里带 `MaterializeDeferredPages = true`，`SdXImpressDocument::getRendererCount/getRenderer` 收到后调用 `OfdFastDocument::PrepareForExport()`：逐页完成转换（GUI 下带进度条并保持响应），不做 ODG 的导航属性写入。因此导出结果中，已修改页用当前 Draw 内容，其余页完整输出；失败时抛 `RuntimeException`，导出不产生目标文件。

## 已知限制

- **字体不嵌入。** `PublicRes` 只写字体族名，读取端用自己的字体渲染，字形与原文档内嵌字体不同（渲染比较中文字页约 1–5% 像素差异，无文字页 0.0–0.5%）。`FontFile` 需要 VCL 暴露字体文件路径（`PrintFontManager` 目前是 `vcl/inc/unx/` 私有头），留待后续阶段。
- 组透明度按对象透明度近似；多对象组会在报告中记录降级。
- 渐变填充、阴影、纹理填充、图案遮罩、`ARC/PIE/CHORD` 走局部栅格化（矢量性丢失，但范围受限）。
- 虚线由 VCL 记录为逐段折线，导出后是多个描边段而非 `DashPattern`。
- 填充规则按非零环绕输出（OFD 默认），显式的 even-odd 空心形状可能表现为实心。
- 链接、批注、表单域、动画不导出（仅静态页面内容）。
- `TextCode` 的 `DeltaX` 逐字符写出，连字/字距调整（kashida）不单独表达。

## 测试与验证入口

```sh
# 包写入：页尺寸、资源复用、原子写入、失败保留目标
make CppunitTest_filter_ofd

# 预览页物化 + 每页纸张尺寸（新增 testExportMaterializesDeferredPages）
make CppunitTest_sd_ofd_edit_test

# 端到端：OFD → ODG → OFD，结构、逐页 PhysicalBox、渲染比较
validation/run-ofd-export-acceptance.sh /path/in.ofd /tmp/accept

# 独立阅读器（ofdrw）读取与渲染
validation/ofdcheck/run.sh inspect /tmp/accept/cli/in.ofd
validation/ofdcheck/run.sh text    /tmp/accept/cli/in.ofd 4
validation/ofdcheck/run.sh render  /tmp/accept/cli/in.ofd 4 96 /tmp/page5.png

# 导出对话框过滤器列表
validation/check-export-filters.py <uno-port>

# 混合纸张尺寸样本（每页一个 master page + page layout）
validation/make-mixed-odg.py in.odg mixed.odg 210:297 148:210 297:210
```

`LO_OFD_DEBUG=1` 打印导出阶段与逐页统计；`LO_OFD_FAIL_EXPORT=1` 注入一次写出失败用于验证目标文件保留。
