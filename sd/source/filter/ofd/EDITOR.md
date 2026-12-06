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

当前页取自 `SdrView::GetSdrPageView()->GetPage()`，与显示一致；`SwitchPage` 与 `ModeChanged` 都会重新请求。

## 单页转换的四段

1. **文档初始化**：页序、页尺寸、稳定页标识（`SdrPage::GetUniqueID()`）、阅读预览对象（`OfdPageObject`，每页一个）。
2. **单页数据准备（后台线程）**：`OfdEditSource::visitPageData()` 在 worker 线程解析一页，把 `ofd_draw_object` 深拷贝为 `OfdDrawRecord`/`OfdPageData`（引擎载荷只在回调期间有效）。裁剪图片的投影区域在这里算出并回填给引擎，决定栅格化范围。产出与 Draw 模型完全解耦。
3. **单页对象创建（主线程，按时间预算分批）**：`OfdPageBuilder` 逐条记录调用原有 `importOfdObject`（文字、路径、图片、分组、裁剪、渐变、混合、链接/批注元数据），每批约 8 ms 后交还事件循环。嵌入字体在整页开始前用 `activateFonts()` 激活，避免回退字体改变字形尺寸与文字/路径判定。对象先进入未挂接的临时 `SdrPage`，因此界面看不到半成品。
4. **提交（主线程，一次，可回滚）**：核对会话/页标识/页未被用户改动后，由 `applyOfdPageCommit()` 按「链接区域（暂存页）→ **页面快照** → 链接目标与动作资源准备 → 主控页与尺寸 → 对象交换 → 点击动作 → 批注 → 文档属性」顺序执行，全部成功才算完成。快照必须在准备之前：链接指向本页时锚点会插进当前页，若先建锚点再快照，回滚会把它重新插回。点击动作必须放在交换之后：链接区域的 UNO shape 只在其属于活动页面时才存在。每一步都记入 `OfdPageCommit`：失败时先恢复 `ActionResourceNames`/`ActionCount`/`DestinationCount`（否则重试会引用已被回滚删除的属性名，或跳过锚点编号），再恢复预览对象与原始对象列表、还原页面尺寸/边框/主控页/版式、删除本次写入的 `OFD destination` 锚点、删除新增批注、移除新增用户属性，页面回到重试前状态（日志 `ofd-edit-rollback`）。提交不进入撤销栈，也不把文档标记为已修改。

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

1. 页数必须与导入的 OFD 页数一致，否则终止保存。
2. 逐页 `waitForPage()`（后台解析，前台用 `SfxProgress` + `Reschedule()` 驱动进度、保持响应），随后整页同步建模并提交。
3. 最后写入 `LoongOffice OFD Navigation` 文档属性，并用稳定页标识解析跨页目标的锚点。

保存被取消（GUI 下确认框回答「否」）、页码不符或任一页转换失败时返回 `false`：`Save`/`SaveAs` 置错误码并直接返回，目标文件保持原样，编辑会话与已完成的转换、用户编辑、撤销历史都保留，可再次保存重试。转换本身不产生撤销项，也不改变「已修改」状态。

注意语义边界：屏障在写文件之前就把当前文档的页面物化为 Draw 对象。若之后 ODG 写出本身失败，目标文件不受影响，但本次会话已经是「全部转换完成」的状态——这是有意的取舍，避免写出半成品 ODG；需要严格事务语义时应改为先写临时文档模型。

## 打印与导出

未转换页仍是单个 `OfdPageObject`：`sd::IsNativeOfdPage()` 允许该类页面上额外的 `OFD destination` 锚点（跨页链接写入目标页），因此阅读模式与仅转换了部分页面的会话仍走矢量 OFD 打印/PDF 导出路径。已转换页按普通 Draw 对象输出。

导出 OFD（`draw_ofd_export`）时不再使用预览页：过滤器在 `getRendererCount()` 里带 `MaterializeDeferredPages = true`，`SdXImpressDocument` 据此调用 `OfdFastDocument::PrepareForExport()`，先逐页 `waitForPage()` + 整页建模，再分页导出，因此已修改页与未修改页都会按当前 Draw 内容完整输出。`PrepareForExport()` 与保存屏障 `PrepareForSave()` 共用同一段物化代码，区别只是不写 `LoongOffice OFD Navigation` 文档属性。物化失败时抛 `RuntimeException`，导出不生成目标文件。详见 `filter/source/ofd/README.md`。

## 线程与生命周期约束

- 后台：OFD 解析、SVG/PNG 栅格化、裁剪几何计算、字体文件字节。不调用 UNO/VCL 模型。
- 主线程：对象创建、`VirtualDevice` 文字度量、嵌入字体安装、UNO 属性、文档属性、页面挂接、通知。
- `OfdPageBuilder` 引用临时页与元数据，成员声明顺序保证先析构 builder 再析构临时页。
- worker 线程创建、使用、关闭自己的 `OfdEditSource`；`OfdEditSource::open()` 读取全部页尺寸（与阅读器各自的句柄，互不共享）。

## 已知缺口

- 附件动作（`GotoA` + `Attachments`）的样本导入仍报 "Unspecified Application Error"，动作资源路径需要单独定位；`ActionResourceNames`/`ActionCount` 的事务恢复已实现并有间接测试，但没有样本级验证。
- 阅读模式的原生 GUI 打开在本机 WSL 环境会停在错误对话框（关闭 `OfdFastDocument::Attach` 的基线分支同样卡住），因此点「编辑」、保存确认框、真实 `Ctrl+P` 仍需在可用 GUI 或目标平台上验收。

## 本地测量入口

- `make CppunitTest_sd_ofd_edit_test`：功能覆盖（当前页优先、重复请求合并、切页保留编辑、保存屏障、重开校验、转换中销毁文档、提交失败回滚与重试）。
- `LO_OFD_PERF_FILE=/path/x.ofd LO_OFD_PERF_PAGE=9 SAL_LOG="+INFO.sd.ofd" make CppunitTest_sd_ofd_edit_test CPPUNIT_TEST_NAME=testConversionTiming`：打印 `ofd timing:` 并输出 `ofd-edit-parse`/`ofd-edit-batch`/`ofd-edit-ready` 计时。
- `validation/` 下的脚本：同步/异步 ODG 等价比较、整文件耗时对比、驱动原生 UI 的 UNO 验收脚本，以及 `make-ofd-link-sample.py`（在四页样本上注入 `Goto/Dest` 链接，`links` 为跨页、`self` 为自引用；`attachment` 变体尚未跑通，见下）。
