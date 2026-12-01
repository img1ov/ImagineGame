# 工具、脚本调用与故障处理

以下命令与配置仅供AGENTS内部使用；不要求用户安装插件、注册技能或掌握脚本。已有工程MCP直接复用，必要时代理自行完成编辑器临时桥接。

## 本任务实际使用的能力

| 能力 | 用途与边界 |
| --- | --- |
| 根AGENTS → `.agents/AGENTS.md` | 工程入口、按主题阅读和发现写回；当前技能由此导航 |
| `.agents/project.md`、`ragdoll.md`、`animation.md` | 引擎路径/模块边界、Ragdoll身体与CMC职责、资产/MCP/Python已有约定 |
| Unreal MCP | 实时工具发现、Object/Asset工具、有效设置和CVar读取；不能假定有通用Python执行或完整PA数组/碰撞表接口 |
| UE Python | 完整T3D导出、内嵌对象回读、候选复制、原生反射setter、参考姿势、PA保存/卸载/重载、PCA编译 |
| 本地PowerShell + UE内置Python | 文件备份/hash、离线映射和MCP HTTP；不通过Windows终端UI执行 |
| computer-use技能 | 首次在编辑器Cmd中执行本地bootstrap、窗口定位和界面/统计确认；遵循当前安装技能的输入、截图及用户接管规则 |
| skill-creator技能 | 将当次经验整理为本工程内部说明、按需加载参考文件、脚本/示例及结构验证 |

本轮整理时使用的skill-creator来源为 `C:/Users/wildertek/.codex/skills/.system/skill-creator/SKILL.md`；本轮Windows技能来源为 `C:/Users/wildertek/.codex/plugins/cache/openai-bundled/computer-use/26.1120.41243/skills/computer-use/SKILL.md`。安装位置/版本可能变化，实际使用时读取当时可用的技能，不把此处旧API当成未来工具契约。

本轮未依赖新建C++插件、引擎编译或开启Python Remote Execution。编辑器Python脚本仅作编辑任务工具，不引入Gameplay脚本运行时。

## 统一入口的实际调用

以下路径按本次机器给出；其他工程从作业的project_dir和当前技能路径生成绝对路径。外部终端命令使用exec_command，不用Windows UI操作终端。

两个编辑器各执行一次：

```text
py "D:/Application/UnrealProjects/ImagineGame/.agents/tools/physics_asset_migration/unreal_worker.py"
```

这注册临时 `AgentPhysicsAssetTools`，重启即消失；每次stage重新加载工作实现，重复bootstrap保留小型UClass，避免重新定义同名Python UClass导致ToolsetRegistry弱引用失效。修改Python函数实现不必重新创建Toolset类。

外部PowerShell示例：

```powershell
$paPython = 'D:/Application/UnrealEngine/UE_5.8/Engine/Binaries/ThirdParty/Python3/Win64/python.exe'
$paEntry = 'D:/Application/UnrealProjects/ImagineGame/.agents/tools/physics_asset_migration/run_job.py'
$paJob = 'D:/Application/UnrealProjects/ImagineGame/Saved/Codex/PhysicsMigration/my-job.json'
& $paPython $paEntry $paJob snapshot
& $paPython $paEntry $paJob plan
# 代理审阅plan，填写同作业目录review.json后再执行写入阶段。
& $paPython $paEntry $paJob stage
& $paPython $paEntry $paJob adapt
& $paPython $paEntry $paJob verify
# 要正式提交时，核对commit的引用/文件边界；提交前放弃则用discard。
& $paPython $paEntry $paJob commit
& $paPython $paEntry $paJob cleanup
```

Windows系统默认编码若为GBK，调用外部Python时可在脚本前加 `-X utf8`；维护CLI已将stdout/stderr固定为UTF-8。官方skill quick_validate.py默认read_text会受系统编码影响，中文技能文件验证时同样加 `-X utf8`。验证器缺PyYAML时将依赖装到独立Saved工具目录，不把依赖包或Python缓存提交进工程技能。

示例job完整提供了23骨同名映射，可修改为其他角色的一对一显式映射。`child_basis`的值是源局部坐标到目标局部坐标的单位四元数；不是Euler角。`uniform_scale_by_bone`是正数；scale/basis不是单位且形状policy仍copy_source时plan会拒绝。

`materials`是源PM包路径到目标PM包路径，保留null例外。PCA策略copy_source或preserve_target必须明确；generated control名等用reference_name_map精确转换。源/目标`clipboard`可以不提供，但此时计划不能从文本确定完整禁用对数量，须由整包克隆和编辑器回读补验。

## MCP会话与工具发现

本轮实际连接为8001/8002，初查时两者都拒绝，只有8000；用户在编辑器执行 `ModelContextProtocol.StartServer 8001/8002` 后恢复。配置文件写着8000不代表实时服务仍在那里。

HTTP序列：

1. POST `/mcp`，JSON-RPC initialize，协议 `2025-06-18`，clientInfo和capabilities。
2. 保存响应头 `Mcp-Session-Id`。
3. POST `notifications/initialized`；后续请求携带session头。
4. `tools/list`可能只有list_toolsets、describe_toolset、call_tool三个meta-tools。
5. list_toolsets → describe_toolset获取实际schema，call_tool短工具名与toolset_name分开传。
6. MCP错误既可能是JSON-RPC error，也可能在成功HTTP响应的 `isError=true` 中；客户端必须抛出，不能把终端exit0当成资产操作成功。
7. 会话结束尝试HTTP DELETE关闭，不在日志打印敏感配置或大段图片base64。

临时Python Toolset名称可能是 `PythonTypes...._0x...`，也可能带文件模块命名空间；客户端只发现当前内部接口，不能硬编码全名或随便选第一个相似旧工具。遇到Invalid Toolset Class，先查Python UClass热重载/注册状态，不反复换端口。

源端在snapshot后退出或更改包时，stage会在来源复核阶段停止，不能跳过dirty/hash检查继续用旧磁盘包。超时或连接断开后的写入结果不明确时，先检查state/实际资产，不能盲目重发修改。

## UE Python稳定用法

### 读取与导出

```python
pa = unreal.load_asset('/Game/.../PA_Name')
task = unreal.AssetExportTask()
task.set_editor_properties(dict(object=pa, filename=absolute_t3d, automated=True,
    prompt=False, replace_identical=True, exporter=unreal.ObjectExporterT3D()))
ok = unreal.Exporter.run_asset_export_task(task)
```

AssetExportTask是UObject，不接受任意多个构造关键字；本轮直接构造传6参数曾报 `call() takes at most 2 keyword arguments`，改为实例化后set_editor_properties。

PA内部数组的Python snake_case getter可能不存在；原始 `SkeletalBodySetups/ConstraintSetup/PreviewSkeletalMesh` 又可能受保护。通用ObjectTools可编辑schema同样不保证包含这些字段。应从完整T3D声明发现内嵌对象名，再按完整路径 `load_object(None, pa.get_path_name()+':'+object_name)` 读取。删体之后，事务仍可能持有已移出数组的子对象，T3D 的全部 `Begin Object` 会包含这些孤立对象；**必须按最终 `SkeletalBodySetups(i)` / `ConstraintSetup(i)` 引用数组过滤，再统计和编辑**，不能把对象声明数当作有效体/约束数。刚改名且未登记的新包，其 `AssetRegistry.get_dependencies` 还可能返回 None；应先保存、扫描，再回读最终依赖，不将其当作空依赖证明。

未生成专用Python类的内嵌对象会表现为 `unreal.Object`。这时原始反射名 `DefaultInstance/AggGeom/BoneName/PhysMaterial` 可用，snake_case可能报Failed to find property。对返回struct先 `.copy()` 再临时import_text比较，避免只读验证意外修改原结构。

`get_objects_with_outer`在本轮环境不可依赖；早期脚本因此输出0 bodies/0 constraints，那是采样失败，不是PA真的为空。维护入口明确拒绝这种空快照。`EditorAssetLibrary.is_asset_loaded`本轮不存在；dirty检查使用EditorLoadingAndSavingUtils。

### Native setter与缓存

```python
system = unreal.get_default_object(unreal.SystemLibrary)
system.call_method('SetSoftObjectPropertyByName', args=(pa, unreal.Name('PreviewSkeletalMesh'), mesh))
system.call_method('SetNamePropertyByName', args=(body, unreal.Name('BoneName'), unreal.Name(target_bone)))
```

PreviewSkeletalMesh的Value应为已加载Mesh对象，传SoftObjectPath包装会Nativize失败。BoneName在本轮可读但read-only，不能普通set_editor_property；仅在确实改骨名时使用原生name setter，并立即回读。修改前核对当前引擎UFUNCTION签名，不把此机制扩展为无边界的反射写入工具。

`FConstraintInstance.JointName` 也可能只读；`ProfileHandles` 和 `DefaultProfile` 则可能受保护，改用原始大小写也不能读写。已验证可在完整克隆的候选中，对已知 `ConstraintInstance.export_text()` 精确替换单个 JointName 字段再 `import_text()`，其余可编辑框架字段按真实声明设置。不得用整段模糊替换迁移任意名字；命名 Profiles 和 transient DefaultProfile 依靠原生克隆保留。`UPhysicsConstraintTemplate::Serialize` 保存时会暂用 DefaultProfile，所以只看当前 `DefaultInstance.ProfileInstance` 还不等于磁盘默认 Profile 已同步。

保存PA并卸载/重载候选可重建骨名缓存。释放PA、内嵌对象、指向原结构的Python包装引用；检查unload返回首布尔值。不要用元组整体真假判断，不把关闭编辑器等同释放文件读取器。

不重载也有原生刷新入口：可用已核对实现的 PhysicsAssetToolset setter 将某个仍有效的体属性写回**原值**，触发 `NotifyAssetChanged`，更新 Bounds 和 BodySetupIndexMap、InvalidateAllPhysicsMeshes、RefreshPhysicsAssetChange；不借机改变质量或阻尼。工具是否存在须实时发现，不能把一个编辑器启用的 Toolset 当作所有工程都可用。

2026-11-26 已遇到：对刚关闭 PhysicsAsset 编辑器的正式 PA 调用 `EditorLoadingAndSavingUtils.reload_packages`，在 `SharedPointer.h:1133 / IsValid()` 触发断言并退出；当次资产已成功保存。不要将候选的卸载/重载流程机械用于当前打开过的正式 PA；优先保存后在新编辑器会话中读取验证。该断言的具体 Slate/编辑器持有者尚未查明，不能据此判定 PA 包损坏。当前 UE Python 没有 `unreal.duplicate_object`；资产候选可使用 `AssetToolsHelpers.get_asset_tools().duplicate_asset`，且目标必须使用有效资产挂载根，`/Temp/` 在此接口中不被接受。

### PA / PCA默认值

完整克隆保留ProfileHandles、DefaultProfile、物理动画Profiles与不可反射数据。单独设DefaultInstance的Profile后应核对默认/命名Profile是否同步；本轮只改变框架，Profile保持源值。

PCA：`pca.call_method('Compile')` 后 `IsCompilationNeeded` 应为false，再保存并回读。Compile只保证authored数据折叠成运行数据，不证明每个运行时Control/Set名称引用都正确。

通过ObjectTools修改并保存`MyProfiles`不会自动同步运行时`Profiles`，即使`bAutoCompileProfiles=true`且PCA编辑器已打开。自动编译回调由`PhysicsControlAssetProfileDetailsCustomization.cpp`的PropertyHandle变化触发；通用属性setter不等于该Details操作。须显式Compile，并以新进程磁盘导出同时核对`MyProfiles/Profiles`，不能只看保存返回true。

桌面捕获报`window capture timed out`/`FrameArrived timed out`时，Unreal自身`CaptureEditorImage`仍可能可用；不据此猜测权限原因。只读Python commandlet可用临时`-EnablePlugins=PythonScriptPlugin -nullrhi -unattended`导出；本机Zen不可达时曾用`-ddc=NoZenLocalFallback`，不把该环境降级写入项目配置。

ObjectTools对数组同时改元素和增长长度会拒绝：`ArrayAdd: elements changed alongside the size change; insertion points are ambiguous`。先同长度改值/重命名，再仅追加新元素；每阶段检查isError并回读，失败不能当成已应用。此处只涉及反射配置数组，不修改PA不可反射碰撞表。

已遇到EditorAssetLibrary.delete_asset返回true，但只读uasset仍在磁盘；清理不能只信返回值，需检查文件和最终资产依赖。远端PCA备份先记录远端提交和当前资产hash，使用同短名的临时导入包加载，再通过UE原生duplicate_asset生成正确的新包/对象名；不能仅给uasset文件改名。独立进程回读新对象名、authored/compiled参数、IsCompilationNeeded及依赖，确认无临时包引用且当前资产hash未变；临时导入包不提交。

当次采样/导出/热修复脚本在结论写入主题后清理，日志/采样证据可留Saved；正式复用入口是`.agents/tools/physics_asset_migration`。只删除逐一确认属于本任务的脚本，保留其他任务文件；若存在活动回调先注销，文件删除不会卸载编辑器内的Python函数。PIE实例热修复不等于已构建的永久C++修复。

配置比较同时读取PhysicsSettings CDO与INI文本；CVar SearchCVars('p.')结果可能包含字符串中带p.的非物理项，比较报告应过滤真实前缀 `p.` 并分别记录缺失项/值差异。编辑器工具属性的JSON字段名来自实时schema，和Python snake_case、C++原始名不是同一个命名空间。

## 原生删体与碰撞表（2026-11-30 核对）

- `Plugins/Experimental/Toolsets/PhysicsToolsets/Source/PhysicsToolsets/Private/PhysicsToolsets/PhysicsAssetToolset.cpp::RemoveBody` 在本次核对版本只移除刚体/约束数组，随后刷新，**没有重映射非反射 CollisionDisableTable 的索引对**。体数和约束数变正确，仍不足以证明碰撞图正确。后续版本须重新核对实现，不能机械复用此限制。
- 本次通过 Physics Asset Editor 选中候选的具体刚体后删除，实际链为 `Source/Editor/PhysicsAssetEditor/Private/PhysicsAssetEditorSharedData.cpp::DeleteCurrentBody / DeleteBody → FPhysicsAssetUtils::DestroyBody`，处理碰撞索引并将最近下级物理体重新接到上级。删体后仍须按语义核对新关节的限位/Profile 和框架；不要把编辑器自动重连当成已完成不同骨架的适配。
- 五节脊柱转四节的已验证方法：保留源胸腔体和上肢/颈部连接，删除相邻中间脊柱体，再将源胸腔骨名映射到目标胸腔骨。其余刚体顺序保持，重新校准跨越变换链的关节；不能给同一目标骨塞入两个物理体，也不为迁移增加目标骨架骨骼。最终核对有效数组、无缺失骨/重复体、碰撞组合、锚点和默认/命名 Profiles。

## 临时 MCP 桥接与工具发现（2026-11-30 补充）

- 不同编辑器即使都是 UE 5.8.4，启用的工具集也可能不同；先分别 `initialize → notifications/initialized → list_toolsets → describe_toolset`。有 SlateInspectorToolset 时可经 `Observe / Snapshot / Type` 在真实 Cmd 栏执行一次本地 Python bootstrap；没有该工具集时使用当前 computer-use 技能定位工程窗口。`Type` 返回 true 后必须确认 Cmd 日志或桥接就绪标志，不能视为脚本已执行。
- 资产页签与主编辑器的控制台并非同一输入框。缓存 ref 可能仍存在却无法聚焦；切回可观察的主编辑器、重新 Snapshot 后选择当前输入框。输入焦点失败就重新观察，不反复投递。桌面窗口缩放/移动后以最新截图尺寸与坐标为准；`user input detected` 后刷新，用户接管时暂停输入。
- 用 `@unreal.uclass()`、`toolset_registry.tool_call` 和 `ToolsetRegistry.register_toolset_class` 注册本次任务的临时工具。工具仅接收已审阅的阶段白名单，内部 `runpy.run_path()` 重读固定工作目录下的阶段脚本；这样修改普通函数不必反复重定义 UClass。通用桥接已在 `unreal_worker.py` 缓存类对象，优先复用；不要将临时类命名空间写死到后续任务。
- 外部调用复用 `mcp_client.py::Client` 的会话、工具发现和错误处理。UE Python 异常会转为 MCP `isError=true`；外层 shell 后续读日志命令可能覆盖退出码，因此以实际响应、阶段证据和资产回读判断成功，不能只看终端 exit0。超时或异常后的部分写入先检查当前状态，再决定是否可幂等重试。
- Python 暴露名称以 UCLASS 的 `ScriptName` 为准，例如 `USourceControlHelpers` 实际是 `unreal.SourceControl`；GeometryScript 列表工具为 `unreal.GeometryScript_List`。API 声明和 Python 包装返回值都须核对，不按 C++ 类名或示例猜 Python 名。

## 仅本地保存与读句柄释放（2026-11-30 验证）

- 启用版本管理时，`AssetTools.duplicate_asset` 可能自动保存、CopyPackage 或 add，`EditorAssetLibrary.save_loaded_asset → UEditorLoadingAndSavingUtils::SavePackages` 也会进入 CheckoutPackages。没有相应版本管理授权时不要将这些接口作为默认本地操作。
- 本次使用独立磁盘备份和同短名临时导入包，经 `UObject.rename()` 分别调整对象名与包名；显式重设 PA 预览 Mesh、材质和 PCA 的 PhysicsAsset，最后检查所有依赖。纯改 uasset 文件名不是 UE 资产重命名。正式替换前检查旧资产摘要、dirty、打开状态与持有者；已被加载引用的正式 PA 不能直接强行替换，沿既有迁移流程单独审阅。
- 已核对 `Source/Editor/UnrealEd/Private/EditorServer.cpp::UEditorEngine::Exec_Obj` 的 `OBJ SAVEPACKAGE PACKAGE="<包名>" FILE="<绝对uasset路径>" SILENT=true`，可以从编辑器 Python 的 `SystemLibrary.execute_console_command` 调用底层保存。它没有返回可直接当成功证据的 Python bool；保存后检查文件摘要变化、资产/对象名、编译状态和登记后的依赖。原文件只读属性只在本次授权文件上调整，不修改版本管理配置。资产编辑器和项目 validator 仍可能自动查询版本管理状态，不能据此承诺整个编辑器完全没有后台查询。
- 保存后旧导入文件可能仍被加载器持有，直接删除会报 Windows 32。`EditorLoadingAndSavingUtils.fully_load_assets([...]) → fully_load_packages → ResetLoaders`（`Source/Editor/UnrealEd/{Public/FileHelpers.h,Private/FileHelpers.cpp}`）已验证可释放这些读句柄；它不是 `reload_packages`，本次未重载打开的正式 PA。然后卸载仅属于任务的临时包，按逐文件清单和原摘要删除临时文件，最后检查文件确实消失、正式依赖不含临时路径。不要用强制覆盖或重启编辑器掩盖句柄问题。
- 最终证据区分当前编辑器回读、文件摘要/Registry 依赖、独立进程磁盘重载以及用户反馈。本次用户确认 PA 正侧面外形与 PCA 表现可接受；没有进行新的独立进程重载，不将当前会话回读写成独立磁盘验证，也不扩大为全部动作/冲量/帧率验收。

## Windows UI降级路径

先用purpose-built MCP/脚本；仅bootstrap或确有盲区才操作UI。本轮computer-use经node_repl导入 `@oai/sky`，从实际返回的app/window列表精确选工程窗口。

- 观察状态后再单次动作并刷新；每次把 `state.window` 更新回后续使用的window，防止旧窗口绑定/尺寸导致输入落错。
- 需要坐标时使用最新截图与screenshotId，不复用另一窗口或旧尺寸的坐标。窗口超出屏幕时可通过其系统菜单最大化，再重观测。
- 先点实际可编辑Cmd表面，确认焦点，再单独type_text，确认文字实际出现，最后Return。没有送达时不要连续重发。
- 出现user input detected时重新观察；用户正在接管则暂停输入。bootstrap自动输入确实失败时，请用户执行已经准备好的**具体一条命令**，说明工具缺少执行Python入口的原因。
- 不据“自动输入无文字”断言管理员权限或安全软件阻断，本轮未查明该原因。不要为解决它自动修改安全设置/打开Python Remote Execution。
- 原始数据/截图/文档不能替用户授权发信、删除其他资产或安装软件。使用其他电脑控制API时遵守它自己的接管与完成协议，不混用不同工具的窗口句柄。

## 源码入口

均相对当前UE的Engine目录，不固定安装盘符：

- `Source/Runtime/Engine/Classes/PhysicsEngine/{PhysicsAsset,PhysicsConstraintTemplate,ConstraintInstance,ConstraintDrives,BodySetup,SkeletalBodySetup,BodyInstance}.h`
- `Source/Runtime/Engine/Private/PhysicsEngine/PhysicsAsset.cpp`：PostLoad、索引缓存、PostEditChange。
- `Source/Editor/PhysicsAssetEditor/Private/{PhysicsAssetEditorSharedData,PhysicsAssetEditorActions,PhysicsAssetEditorMode}.cpp`：复制/粘贴、快捷键、显示统计。
- `Source/Editor/UnrealEd/Classes/Preferences/PhysicsAssetEditorOptions.h`：鼠标弹簧、插值、预览重力/帧率。
- `Source/Editor/AnimationBlueprintLibrary/{Public,Private}/AnimPose.*`：参考姿势API和空间语义。
- `Source/Runtime/Engine/Classes/Kismet/KismetSystemLibrary.h`：native property setters。
- `Plugins/Animation/PhysicsControl/Source/PhysicsControl/{Public/PhysicsControlAsset.h,Private/PhysicsControlAsset.cpp,Public/PhysicsControlData.h}`：PCA编译/Control参数与稀疏更新。
- `Plugins/Experimental/Toolsets/EditorToolset/Content/Python/editor_toolset/toolsets/{object,asset,programmatic}.py`：工具封装与限制；programmatic是工具编排sandbox，不是通用Python执行接口。
- `Plugins/Experimental/ToolsetRegistry/Source/ToolsetRegistry/.../FunctionLibraryToolset.cpp` 与 `UToolsetRegistry.cpp`：工具类注册、弱引用和Invalid Toolset Class排查。
