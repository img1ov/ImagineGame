# Ragdoll 执行、网络与自动恢复

相关主题：[普通移动](locomotion.md) · [Gameplay/ASC](gameplay.md) · [镜头](camera.md) · [PA/PCA 迁移](physics-asset-migration.md)。

## 当前实现与源码导航（2026-11-28）

- 已接合普通刚体/PhysicsControl 身体、CMC 跟随与网络、Ragdoll GA、恢复批准与 GAS Montage/PoseSnapshot 桥接。选片统一由 GA.SelectRecoveryAnimation 提供（蓝图可接 Chooser/MM），组件没有第二份恢复动画列表；原生空结果沿无 Montage 兜底处理。实际蓝图选片、PoseHistory 与 AnimBP/起身资产适配须分别核对，不能从 C++ 入口推断已接好。TPose 也是有效当前 Pose，进入物理不要求先运行 ABP。
- GTA 是主要组织参考，GASP 仅作单机几何/身体/动画参照。UE Authority/Autonomous/Simulated 不等同 GTA peer owner/clone；只同步 pelvis、朝向和速度不保证 Chaos 全身体一致，也不构成全身体历史回滚。
- 保持现有角色上的单个 Ragdoll 执行组件；按职责拆实现文件，不新建独立恢复组件。使用 PhysicsControl 派生类时替换基类实例，不同时装两份协调器。工程默认不编译、不编写测试代码、不调查 Content；实际三端表现由运行验收确认。

| 主责 | 源码入口（相对 Source/ImagineGame） | 合同 |
| --- | --- | --- |
| GA 阶段/稳定/请求 | Public/Character/Ragdoll/IMGGameplayAbility_Ragdoll.h；Private 同目录 .cpp / _Recovery.cpp | 进入、连续稳定、选择/预测起播/回滚、权威复核、完成/取消/死亡交接 |
| 身体与表现 | IMGRagdollComponent.cpp / _Body.cpp / _Recovery.cpp / _Prediction.cpp / _Animation.cpp；Public `IMGRagdollMeshState.h` | 资源/姿势接管、PostPhysics 采样、身体纠偏、恢复 Pose/Montage 门控与客户端起身预测回滚；Mesh/约束快照独立于 `IMGRagdollMeshState.h`，不被 `IMGRagdollComponent.h` 引入 |
| 物理后端 | IMGRagdollComponent_PhysicsControl.cpp | 控件/BodyModifier 的创建、执行、精确清理；不作 GA 决策 |
| 移动/几何 | IMGCharacterMovementComponent_Ragdoll.cpp；IMGCustomMovementMode_Ragdoll.cpp | 唯一移动生命周期、胶囊跟随、恢复/外部移交、权威几何 |
| 网络/姿态/平滑 | Character/IMGCharacterMovementComponent_{Network,Stance,Smoothing}.cpp；IMGCharacter.cpp | SavedMove/MoveResponse、原生复制接合、附着边界与姿态恢复 |
| 公共数据 | Public/Character/Ragdoll/IMGRagdollTypes.h；GA 私有/TargetData 在 GA 头内 | 移动纯数值 NetSerialize，带资产引用的 RecoveryApproval 保持原生 FRepLayout |

## 网络与数据不变量

- CMC 单独持有 Session/Revision/Inactive-Simulating-Recovering；GA 的 Entering/Settling/SelectingRecovery/Recovering/Ending 是本地业务步骤，不复制第二套移动阶段。角色装配仍负责 Mesh/PA/模型身份。
- 远端玩家 Autonomous 是唯一身体输入来源；Authority 验证并模拟胶囊、批准恢复/结束；Simulated 的本机身体只作表现，不提交目标。AI/本地权威由服务端身体提供输入。专服远端玩家默认不模拟身体，可配置启用消费者；无有效身体不能输出伪稳定零速度。
- FRagdollMovementInput 包含 Session、有效性、物理 pelvis 位置/该点线速度、入场捕获的 CapsuleHeightOffset、FacingYaw/FaceUp；位置走零原点，速度 cm/s。SubmitRagdollFollowTarget 量化一次提交样本；CaptureRagdollInput 在实时 Move 边界按 MaxTargetAge 校验时效并直接返回已缓存样本（不外推）；SavedMove 保存并重放结果，不读取实时骨骼/时钟、不重放身体发射。活动 Ragdoll Move 不合并，重要 Move 检查全部相关字段。
- 服务端复核来源/会话、有限数值、目标距离/通路、高度偏移及步长限速。该合同验证客户端建议和胶囊，不独立证明客户端关节动力学或连续身体稳定。
- FRagdollBodyReference 包含 Session/MovementRevision/Sequence、服务端采样时间、Move 时间戳、认可 pelvis/同帧胶囊位置、物理 pelvis 线速度、朝向/正反面/Issue。Velocity 当前来自接受输入的物理速度并限幅，已不再是胶囊跟随速度；GA 仍直接读取身体线/角速度判稳定。
- 参照沿 CMC 属性及 Packed MoveResponse 发布；成功移动使用 ApprovedPelvis = InputPelvis + ActualCapsule - RequestedCapsule，扣回跟随限制未达到的位移。线上 CapsuleLocation + PelvisOffset 防独立量化漂移。Move 结果供响应消费，属性心跳不超过 0.05 秒及 MaxTargetAge/2；实际送达受网络调度影响，不保证固定 20 Hz，不新增逐 Tick Reliable RPC。
- getter 按当前 Session/Phase/Mode、MovementRevision/Sequence、时效和服务端时钟返回本地世界坐标。早到参照缓存但不启动生命周期；坏样本/失效参照不得牵引身体。MaxTargetAge 默认 0.25 秒，断流清速度并发布 Expired。
- Actor/胶囊位置、速度、模式仍走 CMC/Character/FastShared；`FIMGSharedRepMovement`（FastShared 网络容器，原名沿 Lyra 的 `FSharedRepMovement`，2026-12-02 按本工程命名规则改名）不含专门的 Ragdoll 快照/身体参照，且只供 Simulated，不能代替 Autonomous MoveResponse。协议布局更改后服务端与客户端须同版并重启。

## 入场 Pose、速度与身体平滑

- 首入先等待已有并行动画求值完成，把当前显示骨骼姿势交给刚体，再启用模拟；不为 TPose 强行刷新另一套动画姿势。Detach 使用 KeepWorld，物理前缓存附着、规范基础 Mesh 偏移、碰撞、逐 Body 状态及 Tick/更新设置。不能把网络平滑偏移当作永久附着偏移。自由阶段显式使用 ComponentTransformIsKinematic：刚体自由模拟，但 Mesh 动画组件参考系不由模拟根的 Pitch/Roll 驱动；退出按保存状态还原。
- BodyFrameTick（既有 FActorComponentTickFunction 类型）在 CMC 后、Mesh Primary Tick 前维护已脱离 Mesh 的逻辑参考系，使用原根附着相对变换及当前 Character 基础偏移；MoveComponent 带 MOVECOMP_SkipPhysicsMove/Teleport=None，只换坐标系、不移动刚体。现有 BodyPrePhysicsTick 仍在 Mesh 后更新控制，PostPhysics 读物理混合结果；三段分别承担参考系、控制、采样，不在后两段补写组件变换制造 Proxy/姿势帧错位。Mesh/CMC 依赖在替换、停用、注销时成对移除；无活动模拟身体、恢复冻结或外部附着接管时不再维护自由身体参考系。自定义非角色根附着不沿此根参考系重定位。
- 自由倒地时身体负责接触，胶囊为 NoCollision 的逻辑根。目标为 Pelvis + GravityUp * 入场高度偏移；不逐帧按站立半高/地面探测把胶囊抬起。通路校验用身体锚点路线，恢复时再作完整胶囊查询。自由阶段保留胶囊现有旋转，不把每帧身体 FacingYaw 强设给胶囊；FacingYaw 用于恢复候选。
- 因此低位物理 pelvis 对应的逻辑胶囊可能低于站立半高；恢复到可走支撑时，胶囊会上移到完整站立胶囊的安全高度。这是当前逻辑根合同，与身体表现连续性分责；冻结快照/世界变换补偿不能省略，也不能用把身体一起上拉来消除胶囊高度差。要改为 GASP 式自由阶段贴地抬高逻辑胶囊，必须连同身体参照与纠偏合同另行调整，不能作为一次 Mesh 朝向修复顺带更改。
- 入场将姿态规范到 Stand，保护显示 Mesh 世界变换及平滑偏移；姿态回调不得给已脱离角色根的 Mesh 写相对坐标。模拟端模式接合先保护附着 Mesh，身体接管在模式更新后同步协调，避免先被正常动画/朝向写入一帧。
- InitialVelocity 由角色速度 + 一次移动基底贡献 + AdditionalVelocity 构成；自主端在原基底清除前捕获本地预测发射速度。新鲜入口保留本机显示位置，不直接对齐迟到参照；迟到消费者等待当前有效参照，以参照位置/速度初始化，不重放旧冲量。MaxInitialVelocityAge 默认 0.5 秒。
- 真实已模拟/重启身体保留逐体物理变换、线速度残差及有界角速度；不把运动学身体的缓存角速度当作可信动量。回到运动学时清残留速度。同会话资源重建保留高度偏移；不同会话/资源身份拒绝旧缓存。动画各骨骼的入场线/角速度继承尚未实现。 默认 PhysicalAnimation 转入 Ragdoll 时，在停控件/恢复默认阶段快照前保存当前显示姿势及真实物理动量，复用 RestartPose；缓存必须匹配目标 Session、Mesh、SkelMesh 和 PA。显示姿势包括拥有者视觉补偿，速度仍来自物理刚体；不得把运动学缓存速度作为真实动量，也不重复添加基底速度或发射增量。
- 远端自主玩家的服务端入口在 Walking/NavWalking/Falling 时先发布批准，继续处理在途普通 Move，收到首个同会话有效 Ready 输入才切 Custom；EntryInputTimeout 默认 2 秒。不是 LocalPredicted GA 激活，也不承诺零延迟准入。
- ClientHandleMoveResponse在本地已进入批准的Simulating/Custom身体模式时，按纠偏时间戳找到SavedMove：若历史记录尚未属于当前Simulating会话，而服务器模式仍为Walking/NavWalking/Falling，则只走原生GoodMove ACK，不接受旧位置/速度/模式。该判断也覆盖批准前打包、没有当前RagdollState的迟到响应；新权威结束状态仍先经过ReceiveRagdollMovementState，不被误作旧入场纠偏。已离开Simulating后拒绝旧Ragdoll模式的纠偏；已有批准落位/移交时，响应还须属于当前会话且已反映该落位，不能让跨旧会话或落位前的响应抢回组件。新的权威状态先经版本/Session接收再判过滤，当前会话真实纠偏保持原生处理；日志PreEntryDiscarded、ResponseRagdollSession和PlacementReflected用于核对跳过的具体边界。身体修正在重放后输出一次净位移；历史SavedMove不改。
- 拥有者累计 OwnerCorrectionRemaining，小误差按时间/限速整体平移身体，大误差整体重定位；上传物理 pelvis 加尚未消费的剩余纠偏，已施加位移不再叠加第二次。超距/通路拒绝首次约束回最后认可偏移并重置线速度；普通有效 ACK 不反拉身体到旧绝对位置。
- 观察端以 Reference.PelvisLocation + Reference.Velocity * 有界服务端时钟年龄为身体目标，用同一个 pelvis 点的物理线速度作反馈，分水平/竖直限制速度与加速度，并限制反向牵引。超大误差有整体重定位兜底；这不是完整深穿透脱困或接触安全证明。
- Detached Mesh 不消费普通胶囊相对平滑；身体自己收敛旋转与物理，不用包朝向硬改身体。恢复重新附着后，仅清本会话 Mesh 平滑残差，不清 SavedMove/ACK/RootMotion 历史。蓝图可覆写的采样/选片调用之后必须重检组件、Avatar 和会话。

## GA 准入与自动起身

- UIMGGameplayAbility_Ragdoll 为 InstancedPerActor、ServerInitiated、Independent，支持 OnInputTriggered 或精确 GameplayEvent.Ragdoll；AbilitySet 授予仍走既有链。持有 Status.Ragdoll 和 Gameplay.AbilityInputBlocked，阻止死亡/重复激活；权威 Commit 后取消其他非 OnSpawn 能力。分组本身不代替 Tag/玩法互斥。
- 最短允许时间过后，由拥有者或权威 AI 读取 GetRagdollBodyMotion 的有效物理线/角速度。首次确认双阈值稳定才记录 StableStartTime；连续满足达到有效稳定时长后才尝试恢复，不把首次样本前一个检查间隔算入。稳定中允许单次轻度 Chaos 接触毛刺（未超有效阈值 2 倍）宽限 1 Tick，连续不稳定、硬冲击、无有效样本、检查间隔超过 CheckInterval*2、受击版本变化或会话变化均重置计时。超过 `EarliestRecoveryServerTime + SoftRecoveryDelay` 后，两端按同一服务端时钟平滑放宽速度阈值（最高 `SoftRecoverySpeedMultiplier` 倍）并缩短连续稳定要求（最低 `MinSoftStableTime`），减少坡面/微小抖动导致的长期僵持。
- GA 同时监听 `OnRagdollStarted`、`OnRecoveryStarted` 与 `OnRecoveryApprovalUpdated`（`OnRep_RecoveryApproval` 广播），消除入场和恢复起步的 0~50 ms 定时器等待；`OnRecoveryCompleted` 在权威端以 `SetTimerForNextTick` 触发下一帧完成恢复。达到 `MaxRagdollTime`（相对最后一次激活/受击时间，且受总时长 2 倍硬上限约束；自主代理额外留 `RecoveryStartTimeout` 等待权威）时，若开启 `bAllowRecoveryWithoutMontage`，权威端先尝试一次安全地面落位的紧急兜底恢复（走 PoseSnapshot 平滑混出），找不到安全落位才 `AbortAction`。

| GA C++ 默认项 | 值 | 语义 |
| --- | --- | --- |
| MinimumRagdollTime | 0.5 s | 初始/受击后最短允许时间 |
| RequiredStableTime / MinSoftStableTime | 0.25 s / 0.1 s | 常规连续稳定时长 / 软超时阶段最低连续稳定时长 |
| MaxStableLinearSpeed / MaxStableAngularSpeedRadians | 40 cm/s / 1 rad/s | 身体速度阈值，不是胶囊零速度 |
| SoftRecoveryDelay / SoftRecoverySpeedMultiplier | 3.5 s / 2.5 | 最早可恢复时间后的软放宽起算延时 / 速度阈值最高放宽倍率 |
| CheckInterval / SelectionRetryInterval | 0.05 s / 0.25 s | 稳定检查 / 选择或落位失败后的重试间隔 |
| MaxRagdollTime / RecoveryStartTimeout | 15 s / 2 s | 异常等待上限（先试安全兜底再强制中止） / 恢复启动等待 |
| bCompleteOnMontageBlendOut | true | 权威端在起身 Montage 进入 BlendOut 后下一帧释放移动控制，并保留自然混出；异常取消仍显式停止 Montage |

- GameplayEvent.Ragdoll.Impact 仅权威接收且未进入恢复时延后最早恢复时间，增加 ImpactRevision、清稳定计时；当前源码只有接收，没有伤害/碰撞来源发送链，蓝图接入未核查。它不自动代表每次接触，更不等于已经实现同会话命中冲量/序号同步。
- 玩家稳定建议经 GAS TargetData，绑定 Spec/ActivationKey、Session、Attempt、ImpactRevision、认可身体参照 Sequence/时间及线/角速度。服务端检查尝试顺序、时效、最短时间、资产兼容/合法播放合同及最终几何；无服务端身体时依然是客户端稳定建议加规则复核，不能宣称服务端独立验证连续物理稳定。Simulated 不判稳定、不决定起身。
- 拒绝选片/落位仍保留 Simulating 并按 SelectionRetryInterval 重试。强制异常退出找不到安全落位时可 MOVE_None/禁碰撞并保留身体，救援/重生由上层安排。GA 结束精确清理 TargetData/取消/事件委托、计时器和 Task；死亡先移交身体，Transferred 不覆盖接收者模式。

## 选片、批准与起身表现

- PreSelectRecoveryAnimation / SelectRecoveryAnimation 是 Ragdoll 自己的统一选片入口，不启动 Traversal；GA 的蓝图/原生覆写决定正反面、翻滚及 Chooser/MM，返回 FRagdollRecoverySelection（Montage/StartTime/PlayRate/可选 BodyLocalOffset）。原生默认返回空，按 bAllowRecoveryWithoutMontage 处理，Comp 不再保存 RecoveryAnimations，FIMGRagdollRecoveryAnimation/GetRecoveryAnimations 已删除，不留旧兼容路径。
- 本地结果预检与权威批准共用 CanPlayRecoverySelection：骨架兼容、有效资产、有限合法起点/正倍率、RateScale、Slot、AutoBlendOut、有限非循环 Section 路径以及当前不支持的 Warp 窗口。非零 StartTime 按 Montage 的实际播放范围接受，不再被组件默认 MaxStartTime=0 或重复正反面条目拦截。选择分类归来源；基础校验不证明该 Montage 语义一定为起身，远端建议沿现有激活/会话/稳定/几何规则批准，不在无专服 PoseHistory 时再次跑 MM。反复选片仍应沿批准前失败点调查，不能将打印资产名视为已播放。
- BodyLocalOffset 归同一次选片输出，默认0，无单独按动画的配置表；TargetData 同步该纯数值偏移，权威不接收客户端任意胶囊位置，而是从认可身体输入重做 QueryRecovery/BeginRecoveryAt，复核偏移有限性、MaxTargetDistance、完整胶囊/支撑/通路。带资产引用的 RecoveryApproval 继续原生 FRepLayout，复制批准的完整 Selection；TargetData 布局变化要求各端同版。没有同时新增 USTRUCT 或第二套复制入口。
- 选片前的零偏移 QueryRecovery 只提供 Context.Placement 提示，结果由 Context.bHasPlacement 表示；未找到时填当前胶囊变换且标无有效提示，不提前拒绝可能带匹配偏移的选片结果。回调后不要求胶囊变换与回调前逐值相等，也不回拉旧变换；仍要求同 Session、Simulating/实际 Ragdoll 模式、Mesh/AnimInstance/PA 身份与受击版本有效，最终统一重查选中偏移的当前几何。资源身份变化需重新选，不以放宽几何前置为由接受旧姿势来源。
- BeginRecoveryAt、PrepareRecoveryPresentation、CompleteRecovery 可能触发外部回调；GA 捕获原 Session 并在返回后复核，再批准、访问 Action 或结束能力。旧动作失效只退休本次调用，不对新动作调用 AbortAction/EndAbility；紧急无片兜底同样遵守。Comp 的本机结束清理复核原 LocalSession/移动快照身份，快照安装在释放身体后重检 Session/Attempt/Phase，避免旧结束路径覆盖新姿势/资源。
- 模拟端门控按批准 Montage/PlayInstanceId 及会话接合，不按资产列表分类；活动 Ragdoll 的早到 Montage 先等待批准，已批准的资产引用/实例晚到同样等待。旧结束实例丢弃，旧会话批准不能接管新会话，同资产的新实例在旧会话结束后不被旧结果永久阻挡；阶段变化唤醒现有 ASC 重试，组件卸载沿原有精确退订。未收到任何 Ragdoll 生命周期或批准事实时，单凭一个原生 GAS Montage 包无法辨认来源；此边界仍需晚加入/极端乱序运行验收，不宣称仅凭删除列表就有原子跨通道同步。
- 当前会话的批准资产已明确（或明确无片/已结束）时，不拦截不同资产的其他 Montage；bApproved=true 且 bSkipMontage=false 但 Selection.Montage 尚未解析时仍等待 RagdollMontageReference，不能把未解析引用当作已知不同资产而误放行。
- 批准前核对 Montage 骨架、Slot、有限且非循环的 Section 路径、正倍率/RateScale、AutoBlendOut；当前拒绝 MotionWarping 窗口，没有恢复专属 Warp 目标/重放合同。MM 输出 Sequence 后须由后续适配明确映射到 Montage 时间，不能直接当作相同秒数。
- QueryRecovery/BeginRecoveryAt 共用 CMC.BuildRagdollPlacement：先做轻量数学输入校验，量化位置/Yaw 后对最终量化结果执行一次完整物理校验（站立胶囊重叠、可走支撑/边缘、范围/重力/平面约束、身体匹配点两段 LOS 及必要扫掠）。FloorClearance 仅用于恢复；静态入场净空不证明整段动画手脚空间。地面落位阶段由 FIMGCustomMovementMode_Ragdoll.ResolveWalkableFloorPosition 在自身职责内读取胶囊/重力/设置，对照 GTA5 `CTaskGetUp::FixupClipMatrix`（2026-12-03 优化）：以低位骨盆高度（`BodyLocation + min(HalfHeight*0.5, 30 cm)`）作为探地起点并在遇到 `bStartPenetrating` 或高于骨盆 `35 cm` 的头顶遮挡时向下绕过（最多 3 次）；`BodyLocalOffset` 为零时两段 LOS 先从 `BodyLocation` 水平连至候选胶囊内同骨盆高度的低位锚点（底端留 12 cm 余量），再竖直向上连至站立胶囊中心，避免低矮斜坡/屋檐下沿挡死对角斜线；默认环搜为 `RecoverySearchRadius = 160 cm`、`3` 环（偶数环半步长交错）、`12` 采样点，不改网络协议布局。`ComputePoseFacing` 在 `bInvertFacingWhenFaceUp`（默认 true）下让仰躺朝向指向脚方向，躯干近竖直靠墙时回退至胸前法线水平投影。
- 权威先发布 Recovering 并让身体冻结当前 Pose，再移动/旋转恢复胶囊、恢复碰撞及 Walking。CMC 保持普通输入/跳跃/姿态/Controller 朝向约束，允许正常 RootMotion；胶囊与自由身体不能同时驱动位置。
- FRagdollRecoveryRepState 是表现批准，关联 Session/ActivationKey/ImpactRevision/Attempt、Selection、PlaybackServerTime、MontagePlayInstanceId、批准/跳过/结束；保留原生 FRepLayout 追踪资产引用晚到，不新增逐帧进度 RPC。CMC 仍唯一决定移动阶段。
- PrepareRecoveryPresentation 与 `EndLocalSession(Recovered)` 共用 `InstallRecoveryPoseSnapshot`，从冻结身体（含合并包直达 Recovered 时的即时快照）取 FPoseSnapshot 安装到 AnimInstance 的具名 RagdollRecovery，释放物理保持后仅将旧脱离 Mesh 参考系到新附着 Mesh 的反变换下推到 `PelvisBone`（`ParentIndex == 0`）并保持 `LocalTransforms[0]`（`root`）为 `Identity`——既避免把反向偏航写在 `root` 上导致本地空间混出时 `root` 与 `pelvis` 在 ±180° 分支割线上叠加转出 360° 整圈，又不扰动 `ik_foot_root` / `ik_hand_root` 等非模拟 IK 根骨以免起身期间带动 FootPlacement 脚部乱蹬。无 Montage 兜底（`bSkipMontage`）在存在 AnimInstance 时同样安装快照混出，无 AnimInstance 的专服不阻塞。GetRecoveryPoseWeight 使用 SmoothStep 曲线按本机实际准备时刻混出（默认 0.2 秒），不因 `RecoveryApproval.bEnded` 或 `bSkipMontage` 提前硬切；混出期间保持协调器 Tick 且暂缓默认 PhysicalAnimation 重启。混出归零只经 FinishRecoveryPoseBlend 退休计时及本方 Mesh Tick 覆盖，保留 PreparedSession/PreparedAttempt 和 AnimInstance 具名快照；这些标记由新会话/新尝试/资源解绑清理，快照由下次同名安装替换或 AnimInstance 销毁释放。业务完成、权重计时结束及动画图不再消费快照是不同边界，不能按固定时间删除动画图仍可能读取的快照，也不能把正常恢复结束误当作漏播后重装旧快照。
- ReleaseBody 在恢复规范附着及清除本会话 CMC Mesh 平滑后，调用 UIMGCharacterMeshComponent::RebaseFinalizedPose，将当前已发布组件空间骨骼也重表达至新组件坐标系，并在 `USkinnedMeshComponent::FinalizeBoneTransform()` 后立即调用 `UpdateChildTransforms(EUpdateTransformFlags::OnlyUpdateIfUsingSocket)` 与 `RefreshFollowerComponents()`，确保直接挂在主 Mesh 骨骼/Socket 上的子组件（如带二次物理的背包或挂枪）及 Follower 组件同帧回到正确的世界挂点，不在该帧停留在旧骨骼×新组件变换上。只补偿 FPoseSnapshot 的 root 要等下一次动画求值才生效，会让消费者先看到新 Mesh 变换配旧骨骼坐标。重表达仅在本方从 detached 恢复原附着时执行，不覆盖外部接管；等待/退休旧并行求值，不额外求值 ABP、不重复分发动画事件，也不移动刚体。该接口归主 Mesh 类型而不反向依赖 Ragdoll；原生普通 USkeletalMeshComponent 没有此工程发布接口，仅保留下一次求值的快照补偿。修正后的视觉仍须用户构建运行验收。
- 主 Mesh 交接与 Part 消费须覆盖不同阶段：GA 定时器可在本帧 PostPhysics 后才批准恢复并释放身体；纯外观 Part 由自身生成处配置 PostUpdateWork，保留对主 Mesh/协调器的依赖，读取 Latent/TimerManager 交接后的最终主姿势。协调器不反向驱动 Part Tick，不补调用 Part 动画求值，也不为了外观把整个 PostPhysics 物理采样后移；本机 Tick 调度不新增复制入口。具体合同见[装备表现](equipment-presentation.md#多-mesh-挂接retarget-与-ninjaequipment-参考)。
- 对照 GASP `On_RagdollMode_Exit` 四步：胶囊碰撞还原、恢复快照、批准后播放与结束、默认物理恢复已有对应职责；当前 Ragdoll 源码没有 `OverridePoseHistoryFromOwningMesh` 调用，MM 当前物理姿势历史注入仍属选片适配待办。默认物理恢复按 `ShouldRunDefaultBodySimulation` 等待恢复快照混出结束，不是 GASP 的“先关闭速度乘数、DelayUntilNextFrame 后切 Profile”逐节点实现；实际 AnimGraph 仍须消费快照/权重及 Montage Slot。
- Authority 与 Autonomous 显式执行原生 PlayMontageAndWait（`bStopWhenAbilityEnds=false`，异常取消/中断由 `EndAbility` 显式停止 Montage）；拥有者按服务器开始时间及 RateScale/Section 计算迟到播放位置。模拟端通过 ASC prerequisite 等待批准、同一 Montage/PlayInstanceId、模式/落位和本机姿势就绪；不依赖运行 GA。结束先到不得重启旧 Montage。
- IsRagdollRecoveryReady 按角色使用不同落位事实：Authority 沿 RecoveryAppliedSession，Autonomous 沿已执行批准落位的 LocalPlacementSession，Simulated 沿原生 Walking 模式接合；都要求当前 Recovering、有效 CMC/Walking 且不处于 SavedMove 重放。自主端 RecoveryAppliedSession 表示后续接受的服务器 MoveResponse 已反映落位，不应再作为释放本机冻结姿势/播放起身的门槛，否则会在服务器已启播后额外等一轮移动 ACK。协议、ACK 推进、旧纠偏过滤及 RootMotion 重放不因这个表现准入修正而放宽。
- 对照 Traversal 的 `StartTraversalExecution`：同一来源提供 Montage/StartTime/PlayRate，自主代理在选片通过且本地 `PredictRecovery`（`QueryRecovery` + `CMC::PredictRagdollRecovery` 落位/冻结/切 Walking + `PrepareRecoveryPresentation` 释放保持并安装 `RagdollRecovery` PoseSnapshot）成功后，在同一个 `FScopedPredictionWindow` 内立即本地启播 `PlayMontageAndWait`（`bStopWhenAbilityEnds=false`）并提交 `ServerSetReplicatedTargetData`；本地落位或启播失败则直接回滚且不发送无效请求。权威复核同一请求，接受时发布 `RecoveryApproval`（含 `MontagePlayInstanceId`）与 `ReplicatedRagdollState(Recovering)`，自主代理通过 `AcceptRecoveryPrediction` 无缝接合已有播放而不重播；权威拒绝时通过 `PublishRejectedRecovery` 发布单调递增的 `RecoveryApproval.RejectedAttempt`（含 `ForceNetUpdate`），自主代理（或在 `ImpactRevision` 变更、CMC 状态回退至 `Simulating`、预测确认超时及未批准前本机 Montage 中断时）执行 `RollbackPredictedRecovery`：立即停止预测 Montage 并结束 `MontageTask`、清理恢复 Pose、重置 `bRecoveryNotified`、在切回 `MOVE_Custom(Ragdoll)` 前清空速度/RootMotion/自主端平滑并将胶囊复位至 `RecoveryPredictionOrigin`、用 `PredictedRecoveryRestartPose` 与 `RebaseFinalizedPose` 还原倒地身体（同会话重建不叠加 `LaunchVelocityDelta`），且 CMC `PrepareRagdollReplayMove` 通过 `SavedRecoveryPredictionAttempt` 跳过已拒绝尝试的旧 `SavedMove` 重放。若权威批准了不同的尝试/选片（如紧急无片兜底），自主代理放弃本地预测并直接承接权威批准。模拟代理继续沿现有 ASC prerequisite 等待模式/资源/实例齐全，不运行 GA；未修改 Traversal。
- 恢复期 `ActiveRagdollState.Phase == Recovering` 下，`ServerExceedsAllowablePositionError` 对带 AnimRootMotion 的站立移动适用 `AnimRootMotionPositionTolerance`（20 cm）；`GetAutonomousSmoothingMesh` 仅在 `Phase == Inactive` 允许，避免恢复期自主端 Mesh 相对偏移与 RootMotion/FootPlacement 互相打架引起起立抖动。
- `FindPlacement` 在循环外一次性构建 `FRagdollPlacementContext`（含 `Origin` 重叠判定与碰撞参数）复用至全部环形候选点，且在 `ResolveWalkableFloorPosition` 已确认可走支撑的候选上跳过重复地面扫掠，避免贴墙/受阻场景产生数百次冗余物理查询。
- `UpdateRagdollAnimationProperties` 的碰撞轨迹预测按 `Movement->GetGravityDirection()` 与 `GravityScale` 计算重力，每帧实时刷新以保持 GASP `TimeToImpact`/`ImpactDirection` 语义连续（不因低速清零或降频缓存导致护体/挥腿姿态抽搐）；`TearDown` 在销毁/`MOVE_None` 时仅丢弃预测状态而不把胶囊切回 Ragdoll，`ReceiveRagdollMovementState` 与 `RejectRagdollRecoveryPrediction` 共用 `RestoreCapsuleFromRecoveryPrediction` 复位胶囊/速度/RootMotion。
- `UIMGRagdollComponent_PhysicsControl` 将控件所有权与常态 `PhysicalAnimation` 状态分别收口为 `FControlSetupState` 与 `FDefaultPhysicalAnimationState`；私有自建瞬态 `UPhysicsControlComponent` 验证通过后热路径走 O(1) 快速校验（避免每帧逐名查表），左右腿部碰撞忽略批处理为单次 Chaos 队列命令并在物理线程复核 Solver/Evolution。
- 蓝图与 ABP 接入已证实合同（2026-11-30 三端 PIE 验收通过）：
  - `E_MovementModeForAnim` 映射须将 `GetRagdollPhase() != ERagdollPhase::Inactive` 置于 `Switch on EMovementMode` **之前**（不可挂在 `MOVE_Custom` 分支内），因为进入 `Recovering` 首帧 CMC 已切回 `MOVE_Walking`，否则 `MovementMode` 会瞬间退回 `OnGround`、`OffsetRootBone` 进入 `Interpolate` 吞掉胶囊起身转向差值，造成起身前偏转抖动。
  - `PreSelectRecoveryAnimation` / `SelectRecoveryAnimation` 在 `Simulating` 阶段执行，`InstallRecoveryPoseSnapshot` 在选片后进入 `Recovering` 时才装入 `RagdollRecovery` 快照；因此选片须消费 `PoseHistory` / `FRagdollRecoveryContext` / 实时骨骼而非 `RagdollRecovery` 快照，且 `CHT_GetUpMontages` 的翻滚速度门槛须与 `GA_Ragdoll::MaxStableLinearSpeed` 及 `FRagdollSettings::MaxRecoverySpeed` 配套。
  - 2026-11-30 用户已确认三端（Authority / Autonomous / Simulated）入场、物理模拟、预测起身与表现过渡全部通过。
- GAS 正常 End RPC、RecoveryApproval.bEnded 与 CMC 终态没有跨通道到达顺序保证。自主 GA 收到正常远端结束但同会话身体仍活动时，WaitForAuthorityEnd 保留计时/委托和已有 Montage，等待 CMC 的 Recovered/Transferred/中断原因再结束；由 RecoveryStartTimeout 约束等待。进入该等待后不再启动旧 Montage；真实取消、死亡、资源失效和会话替换仍走取消清理。不能在本机 bCompleted 尚未回填时把普通远端完成当作失败而停止 Montage，也不能仅凭正常 End RPC 推断外部接管等于恢复成功。
- bSkipMontage 分支允许自主 GA 先准备本机 PoseSnapshot，只有权威完成 CMC 生命周期；组件 UpdateRecoveryPresentation 同时为不运行 GA/没有 Montage 回调的模拟代理准备无片过渡。合并包直达 Recovered 仍沿 EndLocalSession 的即时快照兜底，不复制逐骨骼姿势。Playback wait/start、Selection fallback、Recovery approved 与 End/Abort 的 Verbose 日志带 Avatar 世界路径、角色及会话；等待日志仅在原因变化时记录，区分 MontageInstance/MontageReference/PoseOrMovement/ServerClock/PlaybackAlreadyElapsed/AuthorityEndMovement。启用方式为 `log LogIMGAbilitySystem Verbose`，日志不能代替三端运行验收。
- 通知窗口中的提前 BlendOut 沿现有 `Montage_Stop/StopWithBlendSettings` → `PlayMontageAndWait.OnInterrupted` 处理，对照 Traversal 的 `HandleMontageStopped`，以取消语义退出已启动的动作，不依赖 `BlendOutTriggerTime`。Ragdoll Task 同样启用 `bAllowInterruptAfterBlendOut`；`OnCancelled` 单独处理启播失败/Task 取消，未批准预测仍回滚。若 `OnInterrupted` 先于预测批准到达，用同一 Action 的 `bMontageStopPending` 保留尝试；同尝试获批后再走既有取消通道，拒绝/超时/替换时按原预测回滚或承接权威结果，避免主动停播被误判为本地落位失败。StopPending 随 StopActiveRecoveryMontage / Action.Reset 清理，无新增复制字段或 RPC。
- `UpdateCharacterStateBeforeMovement` 在 Recovering 保留该 Move 的 `Acceleration`，供 `With Movement Input` 通知及原生移动复制消费；实际 `CalcVelocity` 期间以作用域临时清零，返回后还原。恢复期仍保持 `GetMaxSpeed=0`、禁止跳跃/姿态与 Controller 朝向、清 RequestedVelocity，只允许原有 RootMotion 驱动；不新增第二份输入缓存。
- Authority 在 `bCompleteOnMontageBlendOut` 为 true 时监听非中断的 OnBlendOut（否则 OnCompleted），并于下一帧正常完成恢复；拥有者本地正常播放结束仍等权威，已批准播放的主动中断沿现有 `ServerSetReplicatedTargetDataCancelled` 通道使权威取消/结束 CMC 恢复。正常结束、通知主动停止及死亡/Task 失败保持各自语义。取消时不重写已经在混出的实例设置，保留通知的时长/Profile；立即预测回滚则用 `GetInstanceForMontage` 清掉已离开 ActiveMap 的剩余权重。
- 模拟端起身 prerequisite 对齐 Traversal 的终态边界：同会话、同 Montage/PlayInstanceId 且本机仍有实例时，Recovered/Interrupted 结束允许其继续混出；禁用移动、外部接管等终态仍丢弃。未播放终态实例继续 Discard，晚资产引用不能复活旧起身；Montage 原生停止位仍由 GAS 处理，移动生命周期不等本机尾段。RootMotion 沿 CMC/GAS；本机 PoseSnapshot/PhysicsControl 句柄/逐骨骼结果不复制。实际 ABP 必须消费恢复快照/权重及 Montage Slot 才能显示完整过渡。
- 用户要求的测试兜底：bAllowRecoveryWithoutMontage 默认 true，选不出 Montage 时仍经权威安全落位，并通过 PoseSnapshot 混出完成恢复。此行为优先于旧规划“空 Montage 一律等待”的要求；不是失败落位时强行站起。

## 身体资源与 PhysicsControl

- 动画/选片运动事实统一放在既有 `FRagdollAnimationProperties`：`BoneVelocity` 为 `PresentationSettings.VelocityBone`（默认 spine_05）的世界物理线速度，`Speed` 为其三维长度，以 bHasBodyData 判有效；`CenterOfMass` 为全身有效刚体的质量加权世界位置，`CenterOfMassVelocity` 为连续 PostPhysics 样本的质心位移差商，分别有 bHasCenterOfMass/bHasCenterOfMassVelocity。`SampleTime` 是本机世界时钟，不是服务端时钟。骨骼命名可配置，因此不硬编码为 SpineVelocity；翻滚选择阈值、水平速度和动作许可仍归 GA/Chooser，不能将 Speed/pelvis 速度当作 COM 速度。
- COM 权重沿引擎 `USkeletalMeshComponent::GetSkeletalCenterOfMass` 的 MassScale*GetBodyMass（包含有效非模拟体），增加空体/无质量/非有限值保护，不重复调用无零质量保护的引擎聚合；实现无每帧堆分配。差分历史归 `FBodyExecutionSession`，使用物理世界位置直接加 World.OriginLocation，不借用受 EnableMultiplayerWorldOriginRebasing 控制的 FRepMovement 转换，因此单机/关闭网络重定位也排除原点迁移假速度；连续帧/正时间差才置速度有效。首次采样、跳帧、身体重建、资源/阶段失效均重新建基准；基类 TranslateBody 同步平移历史基准，排除执行器自身整体位置纠偏。后端若覆写 TranslateBody 须维持此合同。骨骼速度与 COM 分别校验，缺少配置的速度骨骼不阻断有效 COM 输出。
- Comp 在 PostPhysics 缓存一次，GetRagdollProperties 只读，不在 GA/ABP Getter 中重采物理。Authority AI 在专服有活动本机身体时也采运动事实，但仍跳过表现预测 Trace；无身体不输出假静止数据。恢复/失效时实时属性清空；`BuildRecoveryRequest` 在调用 PreSelectRecoveryAnimation/SelectRecoveryAnimation 前将匹配 Session 的整份缓存复制进既有 `FRagdollRecoveryContext.RagdollProperties`，作为该次选片的值快照。消费方须看各有效位及 SampleTime，首次无 COM 速度不等于速度零；延后异步选片须自行重检来源/时效，不将旧世界位置当成持续实时数据。
- 上述本机事实不新增 RPC、SavedMove 或 RecoveryApproval 字段；玩家由原有拥有者建议/服务端批准选片结果，观察端播放批准的结果，不根据自身 COM 重选。GA 稳定门槛和 CMC 物理 pelvis 输入保持原合同，支持读取 COM 不代表已开放高速翻滚起身准入。

- `UIMGRagdollComponent_PhysicsControl.DefaultProfile` 默认`PhysicalAnimation`，只在组件启用、移动设施有效且没有活动Ragdoll/恢复身体或未释放外部过渡Pose时运行；None跳过默认控件创建、Mesh改动及默认阶段Tick需求。进入Ragdoll前恢复默认阶段状态，退出会话后重新应用默认；停用、注销和EndPlay清理，不在AutoActivate=false/Deactivate时运行默认Profile。默认表现仍受原有专服身体消费门控约束。
- CMC进入/离开`MOVE_None`及从停用恢复时，通过`OnRagdollMovementUpdated`通知默认身体调度；初始移动模式尚未就绪时协调器可以关闭Tick，进入Walking后必须再次唤醒。移动预测重放仍沿原有`bClientUpdating`门控，普通Walking/Falling切换不额外广播。 默认身体的判定同时覆盖“已批准Simulating但CMC尚未进入Custom”的准入等待窗：这时维持普通PhysicalAnimation，真正切入Ragdoll模式后才保存姿势/动量并退出默认阶段。不能在批准包到达时过早冻结身体，再用旧姿势启动；基类与后端共享ShouldRunDefaultBodySimulation判定。
- GASP本机参考`GameAnimationSample/Content/Blueprints/SandboxCharacter_Mover_Ragdoll`：BeginPlay链创建`CreateControlsAndBodyModifiersFromPhysicsControlAsset`后更新/应用默认Profile；`SetPhysicsProfile`通过`InvokeControlProfile`消费PCA预设，PhysicalAnimation禁用左右腿组间碰撞并请求`Free`关节Profile，Ragdoll恢复腿间碰撞和默认关节Profile。已沿SkeletalMesh组件模板核实实际使用`SKM_UEFN_Mannequin → PA_UEFN_Mannequin`及`PCA_SandboxCharacter`；当前磁盘PA只有`NoLimit/Expanded`，没有`Free`，且调用`bDefaultIfNotFound=false`，所以请求Free不改变约束，不能按名字将其映射为NoLimit。该参考使用Mover，不能把其移动生命周期直接套入本项目CMC。
- 默认Profile名为`PhysicalAnimation`时按用户提供的蓝图参考处理Mesh：左右腿默认各`thigh/calf/foot`三骨，仅对左右两组之间加碰撞忽略，不关闭对环境的形状碰撞；只记录PA本来允许碰撞的组合，清理时成对释放本方忽略请求。关节Profile由`PhysicalAnimationConstraintProfile`配置，默认None保留PA原有约束；显式配置才覆盖。默认阶段始终保存运行时关节属性，因为PhysicsControl跟随动画时也可能WidenLimits；清理后恢复原属性。切入名为`Ragdoll`的PCA Profile时将运行时关节重置到PA默认。所有操作均针对Mesh实例，不修改PA/PCA资产。
- 当前磁盘`PCA_SandboxCharacter`与本项目PhysicalAnimation预设的WorldSpace 3/3、ParentSpace角强度15/阻尼比3、Feet 10/10一致；参考蓝图`Ragdoll_UpdatePhysicsStrengthsFromCurves`的PhysicalAnimation执行口未连接，曲线倍率更新仅接Ragdoll分支。不能将其描述为普通移动时必须额外运行的强度曲线处理。
- 默认与Ragdoll复用同一套PhysicsControl创建、具名所有权验证和清理；通过现有PrePhysics tick在移动、Mesh动画之后更新，关闭后端组件独立Tick。默认阶段复用Mesh逐体/碰撞/Tick快照，另外保存被替换的运行时关节属性和实际添加的腿间忽略组合；物理重建/资产更换不向新刚体恢复旧配置。失败按Mesh/资产/Profile身份记忆，不逐帧重建；Parts变化、物理创建或组件重新启用可重试。新增反射属性需正常重编译并重启编辑器，不能仅凭旧进程CDO判断代码默认值。 默认阶段在更改 Mesh 前核对碰撞 Profile 支持物理且编译后的 PCA 包含目标预设；失败不先破坏现场。
- 默认身体阶段将`Mesh.PhysicsTransformUpdateMode`设为`ComponentTransformIsKinematic`，组件整体仍由胶囊/CMC带动，逐骨骼由PhysicsControl模拟。否则模拟骨盆会经`USkeletalMeshComponent::EndPhysicsTickComponent → SyncComponentToRBPhysics`反写Mesh位置，使世界空间控制目标跟着偏移。该模式与GASP上述蓝图的SkeletalMesh组件模板一致；本项目`B_Hero_Mannequin`原值为`SimulationUpatesComponentTransform`。共享Mesh快照保存/恢复该字段；进入Ragdoll前先释放默认身体并恢复原值，自由倒地随后独立保存状态、设置自身的运动学组件参考系，退出时各自对称还原。
- 默认身体 PostPhysics 在身体混合/采样后接回 CMC 的拥有者视觉平滑；原有 `IsAnySimulatingPhysics()` 门槛会在 PhysicalAnimation 开启后意外关闭该平滑。补偿仅在物理完成后改表现变换，下一帧移动前撤销；Part 必须再等待本协调器，不能将平滑位移注入 PhysicsControl 世界目标。完整门槛与验证边界见[普通移动](locomotion.md#自主代理表现与排查)。
- UE本地版本的`UPhysicsControlBPLibrary::DisableCollisionBetweenBodyArrays/EnableCollisionBetweenBodyArrays`为private C++成员，虽然暴露BlueprintCallable，也不能直接从项目C++调用。项目在PhysicsControl实现内部使用相同的Chaos逐对AddIgnoreCollisions/RemoveIgnoreCollisions语义，先验证刚体及同solver，再批量排入物理线程；`FIgnoreCollisionManager`逐对请求有计数，必须成对增减，不用会清除整个actor忽略表的粗粒度移除API。ImagineGame的`Chaos`依赖只用于私有实现。

- 一名角色只绑定一个已注册/活动协调器；GetMesh/骨架/PA/pelvis 刚体和配置均须就绪。监听 Parts 变化及 PhysicsCreated，创建失败按 Session/Mesh/SkelMesh/PA 记录并先释放再通知，避免每帧重建；修好配置后可 RetryBodyExecution(Session)。资源等待和真实失败分别报告。
- PhysicsControl 只用现有派生实现，硬引用 ControlAsset；创建成功并验证集合/具名资源后才应用 Profile、模拟 BodyModifier 和混合权重。借用组件须显式或唯一空闲，不清空他人资源；只销毁本方记录的 controls/modifiers，恢复借用的 PCA/Tick，自建空闲 transient 实例在停用/注销/EndPlay 释放。
- Body PrePhysics 在移动/动画后更新控制，关闭后端组件的重复 Tick；PostPhysics 依赖该 PrePhysics 及 Mesh。需要时启用专服物理并重建，释放恢复原状态。恢复冻结先停控件及模拟、保留已显示姿势；组件不自行决定何时起身。 直接写 BodyInstance 的模拟/混合属性后，创建与还原均经 FSavedMeshBodyState.RefreshPhysicsBlending 刷新 EndPhysics/cloth 登记，保留每体权重和 bBlendPhysics；常见人形使用内联权重数组，避免原先 TMap 分配；登记时保留“是否需要混合”的真实条件，全零权重不强行保留物理Tick，原本关闭的Mesh Tick在登记后最后还原，避免留下cloth Tick。引擎更新登记接口为 private，不直接越权调用。
- PhysicsControl的BodyModifier直接调用`FBodyInstance::SetInstanceSimulatePhysics`，不会执行Mesh模拟API中的`SetRootBodyIndex`。Ragdoll入场在同步当前可见姿势、应用控件/逐体模拟之后，须刷新`RootBodyData.TransformToRoot`；其计算是当前Mesh相对当前根刚体的变换，`SyncComponentToRBPhysics`会据此反算组件世界变换。OffsetRoot已改过姿势时不能继续用物理创建时缓存的根刚体框架。该刷新只在Ragdoll入场执行，不逐帧重置身体姿势或速度。此处是静态核对后补齐的API合同，仍需正常构建后的入场回归，不作为Part时序A/B的验证结果。
- 组件停用/注销/EndPlay 精确退订 CMC/ASC/Parts/PhysicsCreated、Tick 依赖及前置门控；只结束自己启动的 OwnedSession。外部重新附着是接管，不用旧附着覆盖它；HandOffRagdollBody(Session) 退休本机采样且不恢复身体，旧会话不抢回。MOVE_None 默认保留自由身体。

## 诊断入口

- `Attempting to move a fully simulated skeletal mesh ... Please use the Teleport flag` 出自引擎 `Components/SkeletalMeshComponent.cpp::MoveComponentImpl` 的编辑器警告：检查根 BodyInstance 正在模拟、Teleport=None 且未带 MOVECOMP_SkipPhysicsMove，并没有检查 PhysicsTransformUpdateMode。相反，`SkeletalMeshComponentPhysics.cpp::IsSimulatingPhysics(NAME_None)` 在 ComponentTransformIsKinematic 下返回 false。因此默认 PhysicalAnimation 的“组件由CMC驱动、根刚体仍模拟”配置也可能命中，不能按文字断定组件已经由物理接管或全身都在模拟。
- 本工程在 `Character/IMGCharacterMeshComponent.h/.cpp` 定义 `UIMGCharacterMeshComponent`（独立于 `AIMGCharacter` 的头，避免主 Mesh 类型把 Ragdoll 调用点绑到角色类头），由 `AIMGCharacter` 的 Mesh 默认子对象使用。其 MoveComponentImpl 仅在 ComponentTransformIsKinematic、根刚体正在模拟且 Teleport=None 时补 MOVECOMP_SkipPhysicsMove，移动组件目标参考系并保留模拟身体的世界姿势/速度；其余标志、扫掠和原生返回值继续转交父类。覆盖 CMC 普通/RootMotion 网络平滑等调用路径，不复制两套 CMC 插值，也不屏蔽警告或更改刚体模拟标志。显式传送和 SimulationUpatesComponentTransform 自由身体继续沿原生处理；后者若再报警仍须检查真实非法移动。新增原生子对象类型须正常构建并重启编辑器，不能拿旧 PIE 实例验证新类型。
- 默认 PhysicalAnimation 的瞬转/倒地一帧错向，先按[动画时序诊断](animation.md#物理混合offsetrootbone-与外观姿势时序)区分胶囊、主Mesh目标、主身体和可见Part；检查生产/消费阶段后再调参。
- IMG.Movement.NetDiagnostics 1 对照 RagdollAdmission、RagdollFirstMove 与 Correction 的 Move/Session/ACK；级别 2 增加 RagdollFollow 的物理目标、身体速度与胶囊速度。普通自主端 MeshOffset 的诊断仍见 [普通移动](locomotion.md)。
- Log LogIMG Verbose 查看 Ragdoll Entry 的 Role/Session、PhysicsPoseError、Fresh/Reference、初始平移/速度及胶囊/Mesh/pelvis 朝向，另有 State/ExitRejected；Log LogIMGAbilitySystem Verbose 查看 RagdollGA 与 Montage 前置等待原因。数值异常须结合角色、时间、会话与真实表现核对，日志名称不证明因果。
- Ragdoll 调试已对照 Traversal 纳入 RewindDebugger（非 Shipping/Test 自动注册 `IRewindDebuggerRuntimeExtension`，录制时自动切换 `IMGRagdoll` Trace 通道与 `IMGRagdoll/FrameV1` 事件，无 DebugGraph 视图）。运行时入口位于 `Source/ImagineGame/{Public,Private}/Character/Ragdoll/IMGRagdollDebug{Types,Trace,Presentation,}.*`，编辑器入口位于 `Source/ImagineEditor/{Public,Private}/Character/Ragdoll/{IMGRagdollRewindDebugger,IMGRagdollRewindData,Trace/IMGRagdollTraceProvider,Trace/IMGRagdollTraceExport,Widgets/*}`。
  - 轨道结构：`Ragdoll` 父轨道 + `GA / Recovery`、`Body / Physics`、`Movement / Placement`、`Network / Replay` 4 条子轨道；Details 使用原生 `PropertyEditor` 分轨道展示、每页 32 条分页、完整精度复制与 Recovery Montage / GA 资产超链接（仅点击时 `TryLoad`）。
  - 文本导出：Details 工具栏提供 `Copy frame JSON` 与 `Export visible range`，输出版本 1 分析投影至 `Saved/Debug/Ragdoll/Ragdoll_<ActorId>_<UTC>_<Guid>.jsonl`（64 位整数十进制字符串化，Session 读锁内只拷贝不可变帧引用，解锁后做 JSON 转换与磁盘 I/O）。
  - 视口几何：`IMG.Ragdoll.DebugDraw 0/1`（默认 0）为现场与 Rewind 共用的全局几何开关，不影响录制；已移除旧分级、`IMG.Ragdoll.DebugDuration`、`DrawDebugHelpers` 与世界长文字 `DrawDebugString`。绘制经 `DrawDebugLibrary` + 独立 `LineBatcher` BatchID（`0x494D4752`）按帧清画，不 Flush 其他系统。`FAnimNode_GetUpFullBodyIK` 改为在游戏线程 `PreUpdate` 提交四肢接触与六点坡面探针，工作线程不再调用 `AnimDrawDebug*`。编译与三端运行验收仍由用户完成。

## GTA 对照与明确待做

源码相对本机 GTA 的 src/dev_ng/game；路径根见 [工程导航](project.md)。下列为本地快照事实，不代表全部发行版配置或已经达到相同运行表现。

| 入口 | 已核对事实与 IMG 映射 |
| --- | --- |
| Peds/Ped.cpp::SwitchToRagdollInternal（4769）；physics/gtaInst.cpp::ActivatePhysics | 等待动画、交接当前姿势/速度、切换主物理实例。IMG 保留当前世界 Pose；动画逐关节速度继承仍待做 |
| NetBlenderPed.cpp::Update（243）、UpdateRagdollBlending（1291） | 自由倒地禁普通 heading blending，位置误差转为有界速度/加速度、限制倒拉及分离 XY/Z；IMG 身体纠偏按此分责，参数按 UE 单位制定 |
| GetCurrentPredictedPosition（1573）；NetObjPed::GetStandingOnObjectData（7779） | 载体引用、局部位置及特殊支撑分支；非载体一般外推条件排除 Ragdoll，不能把 IMG 的时间外推说成逐行照搬 GTA。持续载体相对同步/稳定判定未实现 |
| TaskNM.cpp::ProcessFinishConditionsBase（2884）、CheckBlendOutThreshold（2808）、GetSettledTime（6879） | 最短时间后检查真实线/角速度、连续稳定起点，超限重置；有玩家/AI/MP 分档和可选固定 seed 映射的随机稳定时长。IMG 现为固定配置，不照搬未核实的最终调参值 |
| TaskNM.cpp::OnMovingGround（2754）、BumpPerformanceTime（5904）；TaskNMShot.cpp（1377/2535） | 载体参照速度和受击延时由各自来源供给；IMG 的 Impact 接收已接合，发送/后续冲量及载体相对事实仍待做 |
| TaskNM.cpp::HandleDriveToGetup（5935）；TaskGetUp.cpp::ChooseGetupSet_OnUpdate（1583） | 起身匹配按专门间隔/探测就绪节流，受阻重试；驱动到起身姿势还受速度、姿态、生命和最短时间约束。IMG 仅完成选择/重试框架，未实现 NM 主动驱动或 MM |
| Peds/Ped.cpp::SwitchToAnimated（5178）；TaskGetUp.cpp::Finish_OnUpdate（3491） | 先停身体再放置根并反补偿冻结 Pose，clone 不能抢先宣告完成；IMG 以 Pose 桥、权威完成和三端门控映射 |

- GTA 网络位置在 NetObjPed.cpp::GetPosition（3080）取 RAGDOLL_BUTTOCKS 世界参照，PedSyncNodes.cpp（466）可传载体 ID/局部偏移；不是只同步站立胶囊。TaskGetUp::CreateQueriableState/ReadQueriableState（572/587）同步阶段/集合，clone 仍可按本机姿势选片；IMG 首版统一批准的 Montage/逻辑起点/倍率，不能宣称各端 MM 或终姿相同。
- 随机 seed 仅约束消费该 seed 的行为，不能保证 Chaos 接触确定；TaskNM.cpp::SwitchClonePedToRagdoll（6043）复制 seed 也不能证明全骨骼回滚。当前不为没有消费者的随机状态新增复制字段。稀疏姿态约束、深穿透脱困、LOD/预算与载体救援仍需独立范围和运行证据。
- **待做：倒地玩家方向输入（用户要求本轮仅调查，不接入）。** TaskNM.cpp::ProcessPhysics（2627）受 GetPlayerDataHasControlOfRagdoll 或默认 false 的开发开关门控；commands_player.cpp::CommandGivePlayerRagdollControl（2585）显式授权，Ped.cpp::SwitchToAnimated 清标记。摇杆按相机 heading 转为水平力，强度乘输入幅度、质量和行为控制系数，作用于身体根部；标记分支还发 NM look-at/body-turn，无输入时有注释标明 Drinking 来源的随机倾斜，不能当成普通倒地默认控制。
- IMG 当前 Input_Move → AddMovementIntent → AddMovementInput 仍是普通意图链，Ragdoll Mode 不用普通 Acceleration 施力，身体上的 AddForce 只用于网络收敛。以后在现有输入入口分流、身体 PrePhysics 消费有界控制请求，明确 Session/角色/时效、三端准入与稳定计时关系；不直接移动胶囊、不建立第二个输入/移动权威，也不机械照搬 GTA 单位或 NM 行为。

### GTA 起身手部 IK 核对（2026-12-01）

- **当前需求边界：只在起身动画阶段处理手部 IK，其余倒地阶段交给物理；起身动画包含手撑地阶段。** 不能把 NaturalMotion 倒地保护行为当作起身手部 IK 的实现证据。
- 已核对 `task/Physics/TaskBlendFromNM.cpp::DoingBlendOut_OnEnter`（249）创建 `CTaskGetUp`；`task/Movement/TaskGetUp.cpp` 的单片/方向混合起身路径、IK 调用和清理中，未找到为左右手地面接触单独提交 Arm IK 目标的调用。`ik/solvers/ArmIkSolver.cpp::CanUpdate`（1009）在 Ragdoll 时拒绝更新，但退出 Ragdoll 后可以响应其他来源的普通请求；不能由此推断起身专门启用了双手撑地 IK。
- **明确存在的是整身坡面适配。** `TaskGetUp.cpp` 在 `SwitchToAnimated` 后调用 `ActivateSlopeFixup`（4755/4762），按 `CNmBlendOutSet::BOSF_AllowRootSlopeFixup` 决定接入。`RootSlopeFixupSolver.cpp` 使用左右锁骨、大腿和小腿六个探测点（49、436），估算地面坡度；`Apply`（312）修改骨架 root 的 Pitch/Roll 并更新骨架，不独立求解双臂或生成手掌接触点。动画事件 `BlendOutRootIkSlopeFixup` 控制混出（TaskGetUp.cpp:2550、2613）；无事件默认在动画末尾，清理路径也请求混出（429）。
- **已核对的 GTA 起身坡面探测不是左右手射线，且楼梯有专用斜面碰撞层。** `RootSlopeFixupSolver.cpp::RequestProbe`（436）以各探测骨骼世界 XY 向世界 Z 上下扫球，半径默认 0.15 m，锁骨/大腿/小腿分别向上 2/1.5/1 m、向下 3/2/1.5 m，碰撞包含 `ArchetypeFlags::GTA_ALL_TYPES_MOVER`；物理层另有专用 `ArchetypeFlags::GTA_STAIR_SLOPE_TYPE`（`physics/gtaArchetype.h:70`）供楼梯以光滑斜面参与探测，`LegSolver.cpp`（如 602/1172/2731）再单独处理台阶踏面与高低脚。异步等待六组结果，按地图碰撞资格过滤命中（496），上/下半身各取三点构面，两个面的坡度相近才合成法线，否则回退世界 Up（556）。这些是整身坡面采样参数，不能直接拿来作为手掌短距离探测参数，也不能据此承诺逐手贴合台阶。`TaskGetUp.cpp:3443` 读左右手高度用于选择 DropDown 手侧，不是撑地 IK。
- **手臂动画交接与接触 IK 要分开。** `TaskGetUp.cpp::GetDefaultArmsDuration`（3742）读取 `BlendInDefaultArms` 标签范围，配合 `DefaultArmsBlendInDuration`/`OnEnterWeaponArms` 处理默认/武器手臂动画混合；这不是探地撑手。通用 ArmSolver 支持左右手 `ArmsIk` 允许/阻止标签（ArmIkSolver.cpp:197），但当前快照不含实际起身 MoVE network/clip 数据，不能确认具体起身资源是否另外配置此类处理。
- **MoVE IK 下游已补核，仍未发现自动撑手探地。** `rage/framework/src/fwanimation/animdirector.cpp:1126` 经 `CPed::InitIkRequest`（Ped.cpp:32784）绑定 `GetIkManager().GetKinematics()`；`rage/suite/src/move/move_ik.h` 的 `mvNodeIk` 继承 `crmtNodeIk`，后者 `Update`（suite/src/crmotiontree/nodeik.cpp:64）调用该 Kinematics 的 Iterate，`rage/base/src/crbody/kinematics.cpp:51/62` 遍历已注册求解器。`ArmIkSolver` 消费 Request/SetAbsoluteTarget/SetRelativeTarget 提供的目标，本身未见世界探测；全 game C++ 的这些入口调用点中未见通用 GetUp 提交撑地目标。Ped.cpp:32024 的另一条 Arm 目标来源是武器左手握持，TaskNMDraggingToSafety.cpp:207/215 是拖拽者双手抓取，均不能据此认定起身撑地。结论限于这条已核对代码链，不能扩大成所有发行版/资产绝无特殊手部处理。
- **GTA 起身还依赖整体高度与腿部阶段门控，不能简化成只旋转整身。** `TaskGetUp.cpp::FixupClipMatrix`（3944）检查地面和胶囊净空，合法命中后以地面 Z 加 `GroundToRootOffset` 校正动画实体高度（4070、4442）；其注释也明确假定起身资产的 entity matrix 大致在动画 root 上方。`ProcessPreFSM`（1216）设置 `PEDIK_LEGS_USE_ANIM_ALLOW_TAGS`；`IkManager.cpp:2913` 与 `LegSolver.cpp:3459` 消费当前动画的 `LegsIk` 允许标签，未允许时不启用腿部 IK。IMG 中脚已贴地不能证明输入起身姿势的整身高度、骨盆偏移和手部接触正确；后续落地须分别核对原始掌点、脚部 IK 前后骨盆/掌点及手部求解顺序，不能直接扩大手臂修正距离掩盖整体落位错误。
- 已验证的倒地手部处理位于另一条链：`TaskNMFallDown.cpp:273` 发送 CatchFall，`NmRsCBU_CatchFall.cpp::ArmState::tick`（996）独立探测左右手方向（1077），设置手臂目标、可达距离（939–951）、手腕法线（961、1483）及接触强度衰减（1164）；`NmRsLimbs.cpp:632` 将 IK 结果写入期望关节角。该主动物理控制不属于本次起身需求。
- **IMG 已落地独立起身节点：** `FAnimNode_GetUpFullBodyIK` 与编辑器包装仍位于各模块的 `Character/Ragdoll/Animation`，菜单名 `Get Up Full Body IK`。节点由身体、脚部、左右手各自 Float/Curve 权重控制；身体权重启用 GTA5 风格距离节流（默认 25 cm）六点探地、Root 枢轴 Pitch/Roll 坡面旋转、阻尼骨盆高度投影与上坡净空守卫，以及单调站立混出与休眠门控，四肢仅做解析双骨接触 IK，脚部默认关闭以便接外部脚 IK；不读取本主题的身体组件/GA/恢复批准/CMC。参数、生命周期、接图、调试及限制统一维护在 [独立起身全身 IK](animation.md#独立起身全身-ik)。GTA 六点整身坡面机制是参照，双手自动接触与骨盆高度补偿是针对 UE Mannequin 的 IMG 实现，不能反推 GTA 的起身手部配置。

## 外部恢复与空中接管

- 用户明确：落地起身只是保底路线，恢复可由外部动作入口触发；不要求先落地、先稳定或先播放站起动画。完整语义是“退出自由 Ragdoll，并交给已批准的目标执行者”。最短倒地/稳定等待属于需要这些条件的业务路线，不是所有外部接管的组件硬门槛。
- GTA 已核对：`event/Events.cpp:3218 CEventInAir::CanInterruptNMForParachute` 检查当前 ragdoll 与 CanPedParachute；`task/Movement/TaskParachute.cpp:1656 CanPedParachuteFromPosition` 对 ragdoll 检查下降速度、NM 运行时长及后续空中净空；该任务进入时若仍为 ragdoll 切 State_BlendFromNM（约2382），`BlendFromNM_OnEnter:2399` 创建 CTaskBlendFromNM，`AddGetUpSets:862` 提供 NMBS_SKYDIVE_GETUPS 和非 clone 的 CTaskMoveInAir。这里的 GetUp/BlendFromNM 具备空中动作过渡含义，不能按名字限定为地面站起；下落/开伞/碰撞中断还有各自状态检查。
- UE 分责：滑翔/飞行/水中等来源 GA 判断自身入口是否成立并准备资源，通过统一过渡合同与当前 Ragdoll 执行交接；Ragdoll GA 组织本次能力结束/转交。组件提供当前姿势、运动事实和本方资源释放；CMC 批准对齐、速度及目标运动模式。组件/CMC 不反查 Glide/Parachute GA，也不把特定滑翔条件写入 PhysicsControl 派生类。
- 通用过渡须关联 Session/本次请求/接收执行者、批准目标模式/CustomMode、必要对齐和身体参照、承接速度及时间/姿势依据。地面起身入口继续执行地面几何与 Walking 合同；空中接管执行对应空中净空/速度/姿态合同，支持 Flying 或明确注册的 CustomMode。目标资源及放置未就绪前保持 Ragdoll，批准并成功接合后精确退休旧输入/牵引/回调，保留连续姿势及速度；拒绝/失败不提前关闭物理，也不自动改 Walking。旧 GA 的结束清理不能覆盖已接管的模式/身体。
- 三端按批准的过渡合同/模式/身体资源就绪接合；模拟代理不靠本机猜测触发空中动作。正常落地可由 GA 保底策略提出地面恢复请求，Component 不新增自动落地起身计时器。
- 统一外部入口现为 Component.QueryTransition → BeginTransitionAt → CMC.QueryRagdollTransition/TransitionRagdollMovementAt。这些入口不自行发送客户端 RPC，真实准入与客户端请求仍由来源 GA 的 GAS 合同负责；应先准备接收动作、请求移交，成功后再结束旧 GA，不能先 Cancel 旧 GA 并关闭身体再尝试目标动作。组件/CMC 不新增滑翔类引用、ASC 或动作选择依赖。
- 地面 BeginRecovery/BeginRecoveryAt 保留原有起身语义；两种路线共用 CMC.BuildRagdollPlacement 的原位置与量化后几何核对。外部入口要求当前同 Session 的有效身体输入，检查目标模式、单位缩放、重力对齐、胶囊净空、通路与局部放置范围；Walking 要求地面，其余路线不施加地面起身速度阈值或强制落地。各动作自己的最短时间、下降速度、所需空中净空/水域等仍由来源校验。
- SupportsRagdollTransitionMode 为 CMC 的 protected 原生扩展点，默认支持 Walking/Falling/Flying/Swimming 且 CustomMode=0。Custom 必须在实现对应物理的 CMC 派生类显式开放；不能把 Ragdoll 自己作为接收模式，拒绝未知/无效编号。开放模式只声明执行支持，不代替 GA 动作准入。
- CMC 提交前验证 CarryVelocity 有限值及 NetQuantize10 可传输性，使用量化承接速度。位置提交采用 FScopedMovementUpdate；仍处于原 Ragdoll 而移动未达到目标/模式被拒时恢复位置与速度；回调中真实的其他模式接管则结束旧会话并尊重新所有者，不回滚覆盖它。延迟 overlap/物理体积回调先解析，再发布成功结果。
- 目标模式进入前先写入批准传入速度并释放旧朝向占用，再 SetMovementMode；接收模式可按自身物理规则处理实际速度/朝向，旧 Ragdoll 不在之后覆盖它。TransitionVelocity 记录批准的传入事实，当前实际速度仍沿原生移动通道更新。权威 Tick 也兜底退休已被其他模式接管却仍残留 Simulating 的会话。
- 成功结果直接将移动 Phase 退休为 Inactive、EndReason=Transferred，保留 bHasRecovery/bExternalTransition、目标 Mode/CustomMode、承接速度、对齐及原 Session/新 Revision。接收动作自己的生命周期由来源 GA 持有；Ragdoll 不再维持第二个飞行/滑翔状态机。普通旧 Abort/CompleteRecovery 对已移交会话不能重设 Falling/Walking，即使拥有者还在等待原生移动结果。停止/注销旧组件同样不再终止接收移动。
- 网络继续扩展既有 FIMGRagdollRepState.NetSerialize，沿原 CMC 复制属性和 FIMGCharacterMoveResponseDataContainer 回传；位置、模式及持续速度继续由原生 CMC/Character/FastShared 承载，没有新增移动 RPC 或身体逐骨骼复制。Transferred 使结束原因从2位扩为3位；客户端与服务端须同版。外部快照只作批准事实，不从 OnRep 再硬设拥有者位置/速度/模式。
- 自主代理须收到原生真正推进 ACK、对应已批准放置且未被过滤/忽略的移动应答后才能就绪；模拟代理等待当前原生模式接合。原生模式/快照/应答可乱序：OnMovementModeChanged 及接受应答会唤醒组件重检，早到事实不构成可执行信号。地面恢复也区分本机已落位标记 RagdollLocalPlacementSession 和原生接受证明 RagdollRecoveryAppliedSession，避免把一次本机应用快照当成权威应答；已结束且已脱离 Ragdoll 的旧地面快照不再把拥有者拉回起点。
- 接收方使用 (Session, TransitionRevision) 关联自己的 Spec/Activation/执行实例；接收者指针和业务类型不塞进 CMC。GetTransitionMovement 可提前读取批准模式/速度准备资源，IsTransitionReady 才是执行门控；不要用迟到的 TransitionVelocity 每帧覆盖当前速度，持续运动由原生移动通道负责。事件只通知事实，不自动激活 GA；晚加入无完整物理姿势时接收动画必须有后备。
- Component.ReconcileExternalTransition 在就绪后保留本机姿势/世界参照并冻结本方身体，先发旧 OnRagdollEnded(Transferred)，再发 OnTransitionReady(Session,Revision)，避免旧结束逻辑清掉新动画。接收动画用 GetTransitionPose 取得快照及捕获世界变换，完成相对当前 Mesh 的姿势接合后 ReleaseTransitionPose；接收者取消则用 bDiscard=true，仅释放该令牌的本机姿势/资源，不改接收移动模式。旧地面释放入口和裸 HandOffRagdollBody 不得释放新移交保持；旧 Session/Revision 一律拒绝。
- 保持期间根位置继续由新移动模式驱动，Mesh 暂持捕获世界姿势。权威端或客户端已接合后的实际模式被其他动作接走，则释放旧保持并报告 TransitionSuperseded；客户端首次就绪前不能凭仍持有身体就断言接管失败，旧原生模式可能晚于快照到达，由接收 GA 管等待/取消。外部重新附着同样退休本方身体写入；Mesh/PA/组件失效先退休资源再通知，包含已结束旧逻辑会话但仍持接收姿势的情况。BodyIssue 去重同时关联 Session，外部回调后重检令牌再继续。GA 仍负责自己等待资源的超时、取消及精确退订，组件不新增业务计时器。
- 当前边界：已提供通用外部移交/姿势执行与网络接合接口；Ragdoll GA 及地面恢复门控已接合；滑翔/飞行 GA、物种主动行为和 MM/动画资产适配仍未实现。外部动作事实与视觉衔接仍由对应接收者落地，不能将接口齐全视为完整滑翔玩法或三端表现验收完成。
- MOVE_None/执行设施失效会退休接收保持并通知不可执行，不保留永久冻结身体；死亡保留物理遵循既有 bKeepBodyWhenMovementDisabled 策略。正常释放须等组件已准备接合，取消可提前丢弃；旧结束回调中取消接收者后，不再补发该令牌的就绪事件。

## 非人形物种边界

- 当前执行器不是任意 Actor/Pawn 通用组件：Initialize 明确要求 ACharacter 与 UIMGCharacterMovementComponent，身体固定取 Character.GetMesh；普通物理、PhysicsControl 创建/清理及整体纠偏算法不检查人类类型。
- PelvisBone、OrientationBone、FaceUpAxis 是可配置骨架绑定，pelvis/spine_05/Y 只是人形默认值。PelvisBone 实际承担有有效模拟刚体的身体位置参照，可绑定四足/鸟的相应骨盆或躯干骨；朝向默认由参照骨到 OrientationBone 的向量投影计算，特殊骨架可覆写采样，须保留拥有者 GetBodyMovementOffset 合同。各物种分别配置 PA/PCA、约束/质量/控制集合、碰撞和跟随/纠偏参数。
- 物理倒地、采样、联网跟随和生命周期可复用，不等于完整恢复流程已适配。当前 Mode 使用直立且沿重力对齐的 Character 胶囊；地面起身查询和 CMC.IsRagdollRecoveryReady 保持 Walking 合同，外部动作改走上述通用移交。四足长躯干、鸟展开翼的净空不能由该胶囊证明，水平碰撞体/多碰撞体不属于当前实现。
- 鸟的物理坠落/落地可按上述合同配置接入；空中退出 Ragdoll 并承接 Flying 已有通用移动/姿势移交接口，仍需物种 GA 准入与动画实现。不能在 PhysicsControl 派生类直接改移动模式，也不能把通用 Flying 等同于已实现鸟类飞行控制。
- 四足翻身/四肢支撑起立、鸟收翼/展翼/重返飞行等动作属于物种 GA、选择/动画及需要时的主动身体行为。bFaceUp 是单一正反面事实，不足以完整分类动物侧卧/背卧/腹卧和支撑姿态；MM 可读取完整本机姿势，新增决定性分类/网络事实时再按实际消费者扩展。未针对动物资产或运行场景验收，不宣称全部物种即插即用。

## GASP 单机参照（2026-11-26 核对）

- 用户明确：权威/联网组织以 GTA 为主参考，GASP 没有联网，本文仅将其作为单机身体、跟随几何和动画实例；读取到 Mover InputCollection 不构成联网验证，不迁入 Mover 网络架构。
- 已从本地 `D:/Application/UnrealProjects/GameAnimationSanple` 使用 UE 5.8 Python commandlet 只读加载并经 ObjectExporterT3D 导出 `/Game/Blueprints/SandboxCharacter_Mover_Ragdoll` 和 `/Game/Blueprints/MovementModes/BP_MovementMode_Ragdoll`，沿节点 LinkedTo 核对，未调用保存资产。临时证据在 `Saved/Codex/RagdollResearch`；长期入口以资产路径和函数名为准，不依赖临时导出继续存在。
- `SandboxCharacter_Mover_Ragdoll.Get_RagdollTransform` 确实读 `pelvis` 的 RTS_World 骨骼位置；另读 `spine_05`，以 spine-pelvis 和胸部 RightVector.Z 的正负整理水平朝向，通过 MakeRotFromZX 保持世界Z朝上。`ProduceInput` 在 Ragdoll 模式分支调用它，把 RagdollTransform 写入 `S_MoverCustomInputs_Ragdoll` 并加入 InputCmd.InputCollection，朝向另写入 CharacterDefaultInputs.OrientationIntent。它把身体采样与移动消费分开，不在 Mode 内直接逐步读取实时身体姿势。
- `BP_MovementMode_Ragdoll.SimulationTick` 从输入读取上述结构，先采用身体变换，再从身体位置向世界Z下方88 cm做 Radius=30 cm 的 SphereTraceSingle。命中时保持 XY，按 `BodyZ + 86 - Abs(ImpactPointZ - TraceStartZ) + 1.9` 修改目标Z；通常地面在身体下方时等价于 `ImpactPointZ+87.9`。未命中保留身体目标。它使用样例硬编码尺寸，并非适用于任意胶囊的参数合同；IMG 应保持当前实际缩放胶囊半高/重力方向等消费规则，不能原样搬常量。IMG 当前自由倒地胶囊不做逐帧地面抬升，仅恢复时查询完整胶囊落位；两者公式及职责不同。
- 随后以 TargetLocation-StartSyncLocation 计算 MoveDelta，调用 `TrySafeMoveAndSlideUpdatedComponentNoMovementRecord`，该节点明确 `bSweep=false`；朝向来自 OrientationIntent。输出位置/朝向从 UpdatedComponent 读取，速度按 MoveDelta/StepSeconds 填入 Mover SyncState。故“身体参照→地面高度修正→胶囊移动”属实，截图只能辅助观察，不能单凭静态图证明调用链或网络能力。
- Ragdoll 动画资产对应（2026-11-30 文件级核对，未开编辑器）：GASP 侧 `/Game/Characters/UEFN_Mannequin/Animations/Ragdoll`，本工程副本 `/Game/Characters/Heroes/Mannequin/Animations/Unarmed/Ragdoll`；本工程 45 个资产与 GASP 同名（`AM_M_ragdoll_getup_*`、`BS_Ragdoll_*`、`M_ragdoll_*`），GASP 独有 `CHT_GetUpMontages`、`Curve_Ragdoll_Getup_Roll_BlendIn` 未拷入。GASP 的 `SandboxCharacter_Mover_ABP` 引用 `/Game/Characters/UEFN_Mannequin/Animations/Ragdoll/M_ragdoll_poses_injured`，该 Sequence 导入源为 `M_Ragdoll_Injured_Poses.fbx`（`M_ragdoll_poses_OnGround/rolling` 分别来自 `M_ragdoll_OnGround_poses.fbx`、`M_ragdoll_Rolling_poses.fbx`，命名大小写不统一，按磁盘实际名核对，不要按 FBX 名推导）。
- Epic 5.8 官方 GASP 更新说明 `https://www.unrealengine.com/tech-blog/download-the-latest-game-animation-sample-project-now-updated-for-ue-5-8` 确认新 Pawn 通过 Physics Control 的关节马达做 powered ragdoll，涵盖保护落地、受伤、挥动、滚动及 motion-matched getup。它是主动身体与选片参照，不证明跨端物理一致性。
- 身体实现可拆装：普通 Mesh 刚体模拟可作被动身体提供者，PhysicsControl 可在同一批 Chaos 刚体上增加关节驱动、Profile 和 BodyModifier，并非必然是与 Simulate Physics 完全分离的另一套求解器。引擎 `PhysicsControlComponentImpl.cpp::ApplyBodyModifier`（约794行）按 Static/Kinematic/Simulated 调 `FBodyInstance::SetInstanceSimulatePhysics`，并设置 PhysicsBlendWeight、碰撞及重力。直接 Mesh 模拟开关与持续 BodyModifier 更新会争写同一状态，必须只有一个身体适配所有者负责接管/释放；切换时保留姿势/速度并退休旧控制资源，不叠加两个独立驱动者。
- “最终只影响 pelvis”仅能用于描述移动层的消费接口：身体模拟实际影响全部关节、碰撞、角动量、稳定性、正反面和起身姿势；pelvis 是低维移动锚点，不足以重建完整身体。公共适配需覆盖可用性、开始/退出、施加事件、采样身体参照/运动、消费权威纠偏和恢复交接。当前 GetRagdollFollowTarget/SubmitRagdollFollowTarget 已有目标接点，完整身体执行已接合，但此位置接口仍不能代替全身体状态。
- AddMovementInput 的类比在“来源提交→逐步保存→移动层消费”上成立；实际 AddMovementInput 是运动意图，上传 pelvis 是身体模拟结果作为移动输入。建议沿 GTA 分层适配现有 UE 合同：玩家 Autonomous 主导本机身体轨迹，服务端验证输入后重算胶囊跟随并发布批准身体参照，Simulated 消费胶囊与身体参照并运行本机表现收敛。服务端由同一采样复现的是胶囊运动，不是完整身体物理；无需先选定 PhysicsControl 才能实现通用移动层，也不能宣称单靠 pelvis 已支持全身体网络重模拟。

### GTA 参数语义与当前 Ragdoll 试调

- GTA仅静态核对本地源码，没有运行发行版对照。`TaskRageRagdoll.cpp::SetStiffness(0.5)`属于RAGE关节受冲量响应，`pharticulated/joint.h`明确它不等于自由运动肌肉增益，不能照填PCA AngularStrength。`ProcessJointRelaxation`仅在所核对多人分支执行；`ProcessWrithe`有ARTAssetID条件，不能当成通用人形默认行为。
- RAGE `pharticulated/joint1dof.cpp::ComputeMuscleTorque` / `joint3dof.cpp`用角误差及速度误差求角加速度，再经惯性、步长与力矩限幅。NaturalMotion `NmRsEffectorInputWrapper.cpp::setStiffness(s,d)`写入K=s²、D=2sd；UE `PhysicsControlHelpers.h::ConvertStrengthToSpringParams`为K=(2πStrength)²、D=ExtraDamping+2·DampingRatio·2πStrength。只在相同加速度PD、目标/坐标、无额外阻尼且限力条件一致时，才有Strength≈s/(2π)、DampingRatio≈d；数字相近不证明两套求解等效。
- `NmRsCBU_BraceForImpact.cpp`的某个CatchFall激活分支按bodyStiffness/12设置腿6、躯干9、手臂15，CatchFall入口还将手臂减1；腿/躯干阻尼0.5、手臂1。以bodyStiffness=12为样例约合腿0.955/0.5、躯干1.432/0.5、手臂2.228/1。`NmRsCBU_CatchFall.cpp`另有主动髋/膝/踝目标、handsAndKnees分支及阶段逻辑；仅降低刚度不会保证先跪地再后倒。
- **当前用户接受的PCA Ragdoll基线：** ParentSpace AngularStrength/AngularDampingRatio=1.5/0.75，Torso=1.5/0.5、Arms=2.25/1、Legs=1/0.5。部位项仅稀疏覆盖这两个字段，WorldSpace禁用；保留原姿态目标、重力、BodyModifier、力矩模式及其他Profile。已移除早期双膝单独6/1.2覆盖，8/2也不是当前基线。PA保持原样，纯PA屈膝表现可接受，不将PCA下伸腿直接归因于PA锁膝。
- 双膝父/子物理骨为thigh_l/calf_l与thigh_r/calf_r；PA膝约束Swing1/2各5°、Twist Limited 60°，具体轴向依约束框架，不能只凭字段名判断解剖弯曲方向。此次没有扩大关节角度、增加主动跪姿或动态衰减；参数修改后须显式Compile并回读authored/compiled数据，流程见[迁移工具](references/physics-asset-migration/tools.md)。

## PA / PhysicsControl 资产基线

以下为历史迁移与运行时调查记录，参数以当时回读为准，后续资产改动须重新核对。

- 2026-11-29 按用户要求从远端`origin/main`提交`818e01615a8fd36eb9fe5a5dcfc6bf785a8240fa`取回原PCA，经UE原生资产复制另存为同目录`PCA_Mannequin_Stiff`。其Ragdoll ParentSpace为AngularStrength=10、AngularDampingRatio=3，因此使用Stiff后缀；其余authored/compiled字段与远端版完整导出一致，PA仍引用现有`PA_Mannequin`。独立进程回读确认IsCompilationNeeded=false，无临时包依赖；当前调好版`PCA_Mannequin`的文件hash保持不变。该副本仅供原版备份/对照，未更改运行时引用。

- 2026-11-29 用户确认已将旧 `PA_Mannequin_PC` 改名为同目录 `PA_Mannequin`；本轮回读 `PCA_Mannequin.PhysicsAsset` 已引用此正式路径，现为23体/22约束。用户反馈仅PA模拟表现可接受，要求保留PA，只放松PCA的Ragdoll。该Profile的ParentSpace启用，WorldSpace关闭，原AngularStrength=10、AngularDampingRatio=3；当前分部位参数见上方GTA小节，不将早期试调值作为默认。该值为本工程调参，不是GASP逐值移植。
- 本轮曾将 `D:/Workspace/UnrealEngine/Projects/GASPALS` 的 `/GASPALS/Characters/UEFN_Mannequin/Rigs/PA_UEFN_Mannequin` 用作参考；用户随后确认当时开错GASP项目，此处数据只代表该GASPALS快照，不能当成用户原本要对照的GASP。该Rigs目录没有对应PCA，磁盘导出为23体/24约束，包含root与两条calf→pelvis交叉约束，目标则含额外neck_02；不能直接按数组或关节角度全量覆盖。目标22体AngularDamping=5、该参考各体=0是已回读差异，但用户明确保留本工程PA，本轮未修改此阻尼或其他PA数据。

完整复用流程、用户资料包、不同骨架映射公式、统一脚本入口、工具限制及本轮全部参数/原脚本归档见 [PA/PCA 迁移流程](physics-asset-migration.md)。下次迁移由AGENTS先读该入口，不直接重跑Saved中的历史硬编码脚本。

- 2026-11-25 已从 `D:/Application/UnrealProjects/GameAnimationSanple/Content/Characters/UEFN_Mannequin/Rigs/PA_UEFN_Mannequin.uasset` 移植到 `Content/Characters/Heroes/Mannequin/Rigs/PA_Mannequin_PC.uasset`。目标为 Manny 预览 Mesh；原 `PA_Mannequin` 不作为此次修改对象。目标现为23刚体、19胶囊+4盒、22约束、185对可碰撞组合（68对禁用），已在编辑器回读确认。迁移前目标为22刚体、23约束（3交叉约束）、4对可碰撞组合。
- 源/目标骨架骨名对应，但参考姿势和骨长不同，不能直接复制全部关节坐标。2026-11-25 迁移时保留源碰撞形状、BodyInstance、Constraint Profile/驱动/软限位/投影等参数；保留子体 `Pos1/PriAxis1/SecAxis1`，按 Manny 参考姿势重新对齐父体 `Pos2`，旋转父体 `PriAxis2/SecAxis2`，保持源参考姿势下两约束框架的相对角度。直接套用源坐标在 Manny 上的最大锚点偏差约9.43cm；不得用增加阻尼掩盖该几何错误。骨架参考入口为 `AnimPoseExtensions.get_reference_pose(mesh.skeleton)` 的 LOCAL/WORLD 姿势；后续换 Mesh 仍须重新核对参考姿势及形状适配。
- 2026-11-26 按用户指定，以同目录 `PA_Mannequin` 为 Manny 几何基准，修正 `PA_Mannequin_PC` 的22个同名刚体：复制胶囊/盒的中心、旋转和尺寸，保留目标形状名称及其他属性；额外 `spine_01` 无参考项，维持原设置。仍为23体/22约束，BodyInstance、约束框架/Profile、材质、碰撞禁用表和PCA引用沿用上次结果。保存前已确认完整T3D只有AggGeom变化；独立新进程从磁盘导出的目标T3D与保存前修正版完全一致。用户反馈“正常了”，未做新的游戏/网络测试。备份与此次临时脚本/导出已按用户要求清理；热重载断言边界见[工具细节](references/physics-asset-migration/tools.md)。
- 新物理材质 `Rigs/PM_Mannequin_PC` 复制源 `PM_UEFN_Mannequin`：Friction=1.75、StaticFriction=1、FrictionCombine=Multiply并覆盖、Restitution=0、RestitutionCombine=Multiply并覆盖、SleepLinearVelocityThreshold=1、SleepAngularVelocityThreshold=0.05、SleepCounterThreshold=4。依源资产保留 `neck_02/head` 的无显式材质状态，其余21体引用新材质。源 `neck_02` 的 MassInKgOverride 数字为默认100但 **bOverrideMass=false**，不能将该数字加进覆盖质量总和或解释为实际100kg；此次按源设置保留。
- `PCA_Mannequin` 与源 `PCA_SandboxCharacter` 的 authored setup、集合及 `kinematic/physicalAnimation/ragdoll` Profiles 原本一致；此次将其 PhysicsAsset 从旧 `PA_Mannequin` 改为 `PA_Mannequin_PC`。回读 `IsCompilationNeeded=false`，不以只比较 authored 字段代替编译数据检查。PA 的 SolverSettings 同源为 Position/Velocity/Projection=6/1/1、CullDistance=3、UseLinearJointSolver=true、UseManifolds=false，SolverType=World；引擎 `PhysicsAsset.h` 明确这些 SolverSettings 的数值用于 RBAN，不应据此断言它们控制 World ragdoll 的全部迭代设置。
- `Config/DefaultEngine.ini` 的 `[/Script/Engine.PhysicsSettings]` 同源显式配置：`bTickPhysicsAsync=False`、`bSubstepping=True`、`MaxSubstepDeltaTime=0.016667`、`MaxSubsteps=16`、`bSubsteppingAsync=False`、`AsyncFixedTimeStepSize=0.016667`。迁移前目标 Substepping=false、MaxSubsteps=6、AsyncFixedTimeStepSize约1/30秒；该配置影响全工程物理。两边完整 PhysicsSettings 回读一致，1208个 `p.*` CVar 同名同值；不是只比 DefaultEngine.ini 文本。
- 编辑器鼠标弹簧与插值是 `UPhysicsAssetEditorOptions` 的预览设置，不是 PA 关节驱动或 PCA Control 参数。本次两边本来一致：线阻尼/刚度200/750、角阻尼/刚度500/1500、InterpolationSpeed=50；重力倍率1、无GravityOverride、PhysicsBlend=1、UpdateJointsFromAnimation=false、MaxFPS=-1。源码入口 `Engine/Source/Editor/UnrealEd/Classes/Preferences/PhysicsAssetEditorOptions.h`。比较动态表现仍需一致的预览初姿、帧率、地面碰撞、拖拽/冲量及 PCA Profile。
- 迁移轮已完成参数/依赖/编译状态回读与编辑器结构确认；用户实际模拟反馈“效果很好”。这不等于完整游戏运行链、全部冲量/姿态/帧率或网络场景验收。历史导出、适配说明与回读证据在 `Saved/Codex/PhysicsParity` 及实例文档的case-data；该目录原备份和迁移验证备份已于2026-11-26按用户要求清理。Saved只作当次证据，不成为运行时依赖。临时迁移Content已清理；最终PA仅依赖 Manny预览Mesh与新物理材质，没有 UEFN工程或临时目录依赖。

### 运行时调用时序（PhysicsControl 组件）

- 四条刷屏 warning 同源，全部来自 `UPhysicsControlComponent`（引擎 `Engine/Plugins/Animation/PhysicsControl/Source/PhysicsControl/Private/PhysicsControlComponent.cpp`，5.8 已从 Experimental 移到 Animation）。`No physics asset in skeletal mesh`（无 owner 后缀）只可能出自 `CreateControlsAndBodyModifiersFromLimbBones` 的 line 3191；该函数在 `SkeletalMeshComponent->GetPhysicsAsset()` 为空时直接 return false，`CreateControlsAndBodyModifiersFromPhysicsControlAsset` 见失败即整链 return（line 3232-3246），因此控件与 BodyModifier 数为 0，PCA 的 InitialControlAndModifierUpdates 也不会应用。
- `WorldSpace`/`ParentSpace` 是 `GetControlTypeName()`（line 39-50）自动命名的集合，`All` 由 `FPhysicsControlNameRecords::AddControl` 的默认 `bAddToAll=true` 自动加入（`PhysicsControlNameRecords.cpp` line 18-27）；三者只在控件/修饰器成功创建后才存在。`ExpandName`（`PhysicsControlNameRecords.cpp` line 147）命中集合才展开，否则原样当控件名查 → `ApplyControlAndModifierUpdates`（line 3330-3414）报 `Failed to find control/modifier with name ...`。即"找不到集合"等价于"本次调用时一个控件都没建出来"，不是名字拼错。
- 本机 `Saved/Logs/ImagineGame.log`（2026-11-25）对照：13:35-13:36 批次含 `WorldSpace_Feet` 与 `Feet` 修饰器，对应 PCA 的 `PhysicalAnimation`；13:38 起只剩 `WorldSpace`/`ParentSpace`×2/`All`，对应 `Ragdoll`（与上方 PCA 快照 1/2/1 一致）。每批都是"No physics asset"同帧紧跟 ApplyControlAndModifierUpdates，说明调用方没有用 Create 的返回值兜住就调 InvokeControlProfile。
- 触发时机在 `B_ExperienceDef_ShooterCore` 加载后的 Pawn 生成阶段，紧跟其后同一毫秒报 `Controller Parts ... has no available PawnComponent_CharacterParts ... waiting for CharacterPartsReady`（`IMGControllerComponent_CharacterParts.cpp` line 161）。身体网格要等 `UIMGPawnComponent_CharacterParts::BroadcastChanged` 里的 `SetSkeletalMesh` / `SetPhysicsAsset(ForcedPhysicsAsset)`（line 345-359）才带 PA，此时 `GetPhysicsAsset()` 仍为空，故不是 PCA 或 PA 资产问题，而是运行时顺序：先建控件失败，再套 profile。
- 修法与就绪信号：`NAME_CharacterPartsReady`（`IMGPawnComponent_CharacterParts.cpp` line 254 的 GameFrameworkComponentExtensionEvent）或 `OnCharacterPartsChanged` 之后再 Create，Create 返回 true 才 Invoke；换 body style 或 `ForcedPhysicsAsset` 变更后须先释放旧控件再重建。`bWarnAboutInvalidNames`（`PhysicsControlComponent.h` line 1706-1710）只静音不修复。新增 C++ 派生执行器已核对实际 Mesh/PA/身体就绪并管理创建/释放；此前 warning 的具体 BP/AnimBP 调用点仍未调查，接入原生执行器时不能让旧蓝图再建立第二套控件或 Tick。
- UE 5.8 `UPhysicsControlComponent::GetAllControlNames()` / `GetAllBodyModifierNames()`（`PhysicsControlComponent.cpp:3167/3446`）返回线性 `TArray<FName>` 引用；运行时存在性校验应使用 O(1) 的 `GetControlExists` / `GetBodyModifierExists`（`PhysicsControlComponent.h:1639/1643`），避免热路径内层 `.Contains()` 退化为 $O(N^2)$。

### 编辑器工具边界

- 本轮会话 MCP 端点为 ImagineGame `http://127.0.0.1:8001/mcp`、GameAnimationSanple `http://127.0.0.1:8002/mcp`。端口/编辑器状态会变，操作前先验证工程身份。HTTP需先 initialize并保存 `Mcp-Session-Id`，再通知 initialized；不带session直接调用tools会400。内置客户端配置曾指向8000，不能据配置文件认定实时端口。
- 内置 ObjectTools 不提供 PA 刚体数组和非反射 `CollisionDisableTable` 的完整编辑。`ObjectExporterT3D` 可导出刚体/约束结构，但不能代表完整碰撞禁用表；整资产复制保留该表，再逐项适配。`PhysicsAssetEditorSharedData.cpp::CopySelectedBodiesAndConstraintsToClipboard/PasteBodiesAndConstraintsFromClipboard` 会按骨名输出/恢复 `PhysicsAssetCollisionPair`；粘贴先启用所有粘贴体之间碰撞，再按文本禁用，但不会自动删除目标多余约束，不能只粘贴一次就认为拓扑一致。
- Python读取未生成专用包装的内嵌UObject时须用原始反射名，如 `load_object(None, pa_path+':SkeletalBodySetup_18').get_editor_property('DefaultInstance')`；snake_case 可能找不到字段。PA的 `SkeletalBodySetups/ConstraintSetup/PreviewSkeletalMesh` 是受保护字段，不应假定通用getter可读。此次预览Mesh经原生反射 `get_default_object(SystemLibrary).call_method('SetSoftObjectPropertyByName', args=(pa, Name('PreviewSkeletalMesh'), mesh))` 设置；Value传加载的Mesh对象，不能传SoftObjectPath包装。修改后须用完整导出和最终依赖回读确认。
- 已加载uasset可能仍被UE文件读取器占用；仅关闭资产编辑器不保证释放。此次目标无referencer且无dirty修改，备份后关闭编辑器、释放Python资产引用并 `EditorLoadingAndSavingUtils.unload_packages`，再替换同名包、加载并保存。任何后续迁移须重新确认引用/dirty状态及备份，不能直接覆盖已加载或有未保存修改的文件。会话内的 CodexPhysicsParityTools 是此次任务临时Python Toolset，不是工程插件或通用运行时接口，重启即消失；不依赖开启Python远程执行。

## 运行验收矩阵

- 拓扑：Standalone、Listen 主机玩家、Listen 远端玩家、Dedicated 拥有者与第二观察客户端、服务端 AI/无 Controller（核对 bRunPhysicsWithNoController）；专服必须验证未渲染仍完成所需逻辑/Root Motion。
- 运动：原地、运动中/高速击飞、空中落地、坡面/台阶/墙角/低顶、初始重叠、身体/胶囊偏离、通路受阻、睡眠唤醒、冲量重复/丢失及反复受击；角色尺寸/缩放、不同 PA/骨架坐标按实际支持范围验证。
- 恢复：正反面/侧躺、无 PoseHistory/MM 无结果、Sequence→Montage 时间映射、非零 StartTime/RateScale/有限 Section、资源晚到、起身失败/受阻/中断/再受击、Root Motion 结束/混出、姿势过渡与最终支撑。
- 网络：延迟/抖动/丢包/乱序、旧 SavedMove 与快照、GoodMove ACK/真实纠偏/忽略纠偏、入场/恢复/结束同帧合并、结束先到、引用晚到、重新相关/晚加入、Dormancy 唤醒、拥有者断流/退出；确认没有身体→胶囊→身体反馈、双重初速度/冲量、重复恢复与旧回调清新会话。
- 移交：死亡/Reset/重生、ASC换 Avatar、取消/移除能力、组件停用/重注册、Mesh/PA替换、地图切换及动态载体消失；检查资源成对释放且不覆盖接管者的模式/碰撞。按工程约定，运行验收由用户完成，最新代码仅完成静态核对；不得用历史编译结果代替当前运行验收。
