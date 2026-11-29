# 角色输入与普通移动

相关主题：[Gameplay 框架](gameplay.md) · [Traversal](traversal.md) · [Ragdoll](ragdoll.md) · [镜头反馈](camera-shake.md)。

## 输入、GAS 与 Locomotion 职责

- `HeroComponent.AddMovementIntent` 统一处理玩家、自动奔跑和外部 AI 的世界空间方向，再提交 AddMovementInput。输入结束、取消自动奔跑、换 Controller 或 EndPlay 清理意图。原生 AI Path Following 独立；急转回调可能同步取消或替换请求，回调后须复核再提交输入。
- **步态选目标，GE 改目标值。** GA 管准入、互斥和意图释放，HeroLocomotion 用 Sprint/Walk、Aim/Strafe 四个 Tag 形成请求，再按输入方向和姿态选择实际 Gait。只有 Walk/Run/Sprint/Crouch 四项速度属于 `LocomotionSet`，便于各类 GE 共用速度入口，避免 GA 分散写 CMC。Set 构造默认 165/380/585/170，差异由 AbilitySet 初始化 GE 设置基础值。PlayerState 持有的 Set 随 ASC 保留，换 Pawn 读取已有 CurrentValue。
- Locomotion 汇聚属性与步态，统一计算并写入 CMC。基础加速度、地面摩擦、行走制动为组件配置，默认 800/2/800；Hero 按步态、速度、前侧后倍率和 0.3 秒落地窗口派生。Aim/Strafe 冲刺还须满足 50° 方向条件。Crouch 用独立速度属性，Crawl 沿 CMC 限速。组件配置和曲线在预测历史存在期间保持稳定。
- HeroLocomotion 的 `StrafeSpeedMapCurve` 在组件类默认值中配置为可选软引用。BeginPlay 在接合 CMC 前解析一次，未配置或加载失败时记 Warning 并使用前向倍率。权威端与自主代理使用一致的配置，EndPlay 解除移动绑定后释放曲线缓存。
- HeroLocomotion 的跑动相机表现独立于移动参数计算，实现在 `IMGHeroLocomotionComponent_Camera.cpp`，只调用 CameraComponent 的通用入口；扩展遵守下节「移动表现来源与扩展边界」，配置与本地来源生命周期见 [跑动 Shake](camera-shake.md)。
- **单向接合。** Locomotion 通过通用弱委托注册一个 CMC 提供者，CMC 只理解请求字节及 `IMGMovementSimulationContext.h` 中的通用上下文和参数，字段含义由提供者解释。Controller → PreCMC → CMC 的 Tick 依赖供本地输入与表现更新；蓝图覆写 PreCMC 须调用父实现。远端 RPC 按 Move 自带输入模拟，逐 Move 计算和重放不派发 PreCMC 蓝图事件。
- **动态 Set。** GameplayReady、当前 ASC/Avatar、真实 Set 与提供者同时有效才 Ready。等待 Set 时关闭 Tick，CMC 按原生移动。AbilitySet/Game Feature 走 ASC 的 `AddRuntimeAttributeSet` / `RemoveRuntimeAttributeSet`，客户端在 `PostRepNotifies` 后重检。下一次 PreCMC 接合并读取已施加初始化 GE 的值。移除或换绑释放旧代次、恢复接管前参数；物理子步中的 Set 变化等当前 Move 结束再释放。授予方先结束依赖 Set 的 GE。停用、注销、EndPlay 精确退订，旧提供者不能覆盖新提供者。换 CMC 须重新注册。

- Ragdoll 自由阶段独立使用历史身体目标，不将普通 Acceleration 当作身体施力；恢复阶段锁普通移动意图、跳跃及非 Stand 姿态，保留正常 CMC RootMotion。模拟端 Mesh 已脱离角色根时，蹲/爬姿态回调只维护基础偏移/Tag，不写世界 Mesh 的相对坐标。入口准入、旧 Move 过滤、身体平滑及待做的倒地方向输入统一见 [Ragdoll](ragdoll.md)，普通自主代理 MeshOffset 不替代身体纠偏。

## 移动表现来源与扩展边界

- **当前职责归属：** `HeroLocomotionComponent` 可作为普通移动镜头表现的稳定来源，基于既有实际速度、步态、落地等事实，判定是否请求表现、幅度/频率及停止时机。基础 `LocomotionComponent` 保持移动接合、属性汇聚与参数计算职责，CMC 保持移动模拟职责；两者不增加镜头业务分支，不为表现另造移动事实或第二套移动权威。
- **来源判定与通用调度分开：** HeroLocomotion 只通过 CameraComponent 的统一入口提交、更新和停止本来源请求，并管理本方句柄。实例创建/复用、启动间隔、并发替换、释放与清理归 CameraComponent；模式只提供视图策略和效果接收倍率，Pattern/算法只消费明确参数。相机不反查 Locomotion、动画、武器或 GAS，不在每个混合模式重复建立来源驱动。
- **配置与运行时事实分开：** 效果形状、基础幅度/频率、曲线、包络及来源响应范围由配置提供；实际速度、当前状态及由此计算的强度/频率倍率在运行时提供。当前跑动参数在 HeroLocomotion 内联展开；有实际复用或独立编辑需求时再提取纯配置资产，不要求额外创建运行时实例蓝图。配置项须有实际消费者，运行时实例/历史/句柄不作为资源类型暴露，不为固定规则增加无效开关，不用配置覆盖事实所有权。
- **其他业务各自发起：** 走路、冲刺、游泳等由普通移动状态直接产生的反馈可继续从 HeroLocomotion 发起；开火、受击、爆炸及 Traversal 专属反馈由对应业务模块发起，共用相机入口。HeroLocomotion 不发展为所有镜头行为的总调度器；通用实例并发、替换、混合与释放规则不回迁到来源组件。
- **按实际复杂度提取：** 参数、曲线或预设增多时先整理配置，并保留独立实现文件隔开移动计算与表现；不按效果数量或文件行数机械拆组件。当移动表现形成独立状态机、多种表现协作、复杂来源规则或独立生命周期时，再提取专门的移动表现组件，由 HeroLocomotion 提供事实。提取后保持单一请求所有者、句柄和来源身份，旧驱动先释放再交接，禁止两边重复判定、触发或维护相同状态。
- **本地表现边界：** 移动产生的相机反馈仅消费本机事实，不写 ControlRotation、CMC 参数、SavedMove 或复制状态，不新增表现 RPC，不在逐 Move 参数计算、预测重放或动画工作线程发起相机请求。来源结束、取消、失效和切换须成对释放；具体本地视图过滤及清理合同见 [跑动 Shake](camera-shake.md)。GTA 用作执行链和参数语义参考，组件/模块归属按本工程单向依赖落位，不机械照搬其相机类内的业务判定。

## 逐 Move 预测与权威纠偏

- **把模拟输入钉在 Move 上。** 原生 CMC 已记录原生移动状态和输入；外部写 MaxWalkSpeed/MaxAcceleration 或启用子对象复制不会把值纳入历史。AttributeChanged 只更新下一次捕获的输入。ControlledCharacterMove 在缩放前捕获，SavedMove 保存请求、上下文、提供者代次和参数快照。Hero 的规则输入为四项速度，落地剩余时间属于上下文内独立的 `SimulationState`。参数或请求变化阻止跨状态合并，重放按历史输入及纠偏后的起点重算，保留非本组件所有的制动摩擦快照，不回写 GAS 或覆盖实时步态。
- **区分力度与加速度。** Packed Move 传 0–255 的输入力度和原生舍入方向，服务端及重放按当次加速度上限重建物理加速度，避免碰撞降速或合并回退后以旧上限解释力度。力度和请求、上下文变化参与 ImportantMove。权威端按自身 Set 重算，外推保留已接收的输入并采样当前属性。本地权威/AI 不生成客户端 SavedMove，模拟代理沿原生同步、只做本机表现。
- **统一物理入口与速度相关规则。** PerformMovement先接合该Move的请求/上下文；Walking/NavWalking/Falling以及它们相互切换后的剩余时间统一经过StartNewPhysics，按当前模式重新应用同一ApplyMovementRequestForSimulation，不另采实时输入或改写SavedMove。普通地面CalcVelocity仍在每个速度子步更新规则、力度及当前地面摩擦/制动；Falling保持原生GetFallingLateralAcceleration与临时Acceleration作用域，不在CalcVelocity内用原始输入覆盖AirControl。StartNewPhysics将普通地面/空中调用期间的MaxSimulationTimeStep临时限制为原值与1/60秒的较小值，返回即恢复；保留MIN_TICK_TIME和原生迭代上限，极长帧的末步仍可能超过时间上限。根运动、Ragdoll恢复和非普通模式入口沿原生调度。每次规则更新先清bContextApplied/ParameterHash；回调后检查有效性、注册/激活和当前模式，失效时退出本次规则路径；提供者释放则使用已恢复的参数。Packed重放由引擎ClientFillNetworkMoveData装入该SavedMove的力度/方向。此处理减少长步和切换边界的参数滞后，不保证不同碰撞或已丢失输入产生相同结果；低帧率仍需观察额外子步负载。
- **普通地面/空中输入冗余补发。** 原生ReplicateMoveToServer只选择一条最旧未ACK重要Move，方向连续变化时，缺失的多个中间Move可能被当前方向覆盖整段时间；子步更新无法重建这些方向。CallServerMovePacked从原生SavedMoves取当前/双Move之前、最多8条连续未ACK普通地面/空中输入，Walking、NavWalking、Falling及其过渡Move共用相同的模式解包/准入函数；FIMGCharacterNetworkMoveDataContainer在同一Packed RPC附带紧凑的时间戳、世界加速度方向、ControlRotation、压缩标志、力度、请求和原生打包的结束模式。服务端将其与原生OldMove按时间排序，先经原生IsClientTimeStampValid去重，再走ServerMove_PerformMovement；原生Pending/New处理、时间差校验、速度规则及最终位置校验保留。额外历史来自已有SavedMoves，不另养输入队列，容量和排序使用固定/内联存储，不增加等待时间。发送端不跨时间戳重置、提供者代次、上下文参数、Ragdoll会话/版本，也不覆盖动态平台、根运动或外部ReplaySetup；入场/退出时回到原生路径。补发的结束模式仅校验范围，不调用SetMovementMode/ApplyNetworkMovementMode；起跳、落地和离地仍由服务端输入、地面/碰撞查询决定。只传输入，不接受额外客户端位置或参数快照；权威规则仍由服务端计算。新格式要求客户端和服务端一起重编译、重启，不能混用旧Packed格式。额外带宽有明确上限，仍需观察实际包大小和低帧率负载；连续丢包超出窗口、不同碰撞结果和真实权威状态变化仍可需要纠偏，不能保证零纠偏。诊断[MoveResend]只在服务端补处理了此前未收到的冗余Move时输出Recovered/First/Last/New，正常重复包不额外模拟。
- **指纹发现分歧，响应接合权威事实。** Packed Move 带本机 Revision/代次及输入、实际参数两份 32 位指纹，按字宽混合并借用 FNV 常量。两份都不同时可提前要求位置/速度纠偏，即使历史位置差很小；仅无关步态属性不同可随 ACK 更新上下文。指纹不授予客户端限速，也不代替原生位置验证。Packed Move/Response 两端须同版。
- **落地窗口的模拟与重放。** 旧实现用两端各自 World Timer 维持 0.3 秒 `bJustLanded` 并将其作为第 5 项规则输入；联机记录已确认窗口结束处 800/2000 制动不同会触发上下文强制纠偏，历史回填又可重新开启已结束窗口。现已删除该 Timer 和布尔规则输入：Hero 只在 `SimulationState[0]` 保存落地制动剩余时间，规则与 2.5 倍制动归 Hero 解释。CMC 在 `ProcessLanded` 的模拟入口通知提供者，独立于重放中可能被抑制的 ACharacter Landed 通知；该帧只扣除落地后的剩余时间。其余帧在 PerformMovement 结束按本 Move DeltaTime 扣时，静止提前结束子步或碰撞重试 CalcVelocity 不会漏计或重复计时。离地、特殊模式和根运动接管清空窗口；bJustLanded/LandVelocity 仅为表现输出，重放不重触发表现事件。
- **模拟状态不属于属性回填。** `SimulationState` 使用固定上限的内联数值数组，独立校验非负有限值；不参加规则输入指纹/修订号判定，不引入每帧堆分配。PreCMC 通过 CMC 的来源校验接口复制当前状态，下一次真实 Move 继续该状态；SavedMove 合并回退到最早起点，纠偏重放从响应对应的权威结束状态连续推进，并更新各重放 Move 的起点状态，重放后保留最终状态。仅匹配 ACK Move、代次与修订号的已接受纠偏可重设状态；普通 good-move ACK 不回退实时状态。GAS 四项速度继续逐属性修订号回填，真实位置/模式分歧仍沿原生纠偏。提供者解绑/换代清空状态并解除 Capture/Apply/SimulationUpdate 三个弱委托；模拟代理不执行这套状态推进。
- 权威上下文在处理 Move 时留存，响应按 PendingAdjustment 时间戳回传。只在原生推进 ACK、对应 SavedMove 与代次/Revision 匹配、纠偏未被业务过滤时接收。逐属性本机变更标识允许新的合法 GAS 预测覆盖旧权威值；普通 OnRep 保留标识，避免复制乱序让晚到旧值撤销更新。停用/注销/换绑作废旧历史；Ragdoll 和 Traversal 维持各自接管及纠偏规则。
- **场景 Buff 的时序。** GE 的 Duration 不决定执行端。场景触发按施加目标的 Authority 裁定，避免把非复制触发器 Self 的本机 Role 当成服务端判断。客户端可在合法 GAS 预测窗口预测已知操作；服务端独知的生效/到期仍有信息延迟，可能产生首次纠偏。现有速度上限按 Move 切换；如需平滑模拟目标，两端须按 Move 时间推进并保存过渡状态。

## 自主代理表现与排查

- 角色主 Mesh 使用 `UIMGCharacterMeshComponent`（声明/实现位于 `IMGCharacter.h/.cpp`）；它只适配运动学组件参考系移动与逐体模拟的边界，不改 CMC 预测、ACK、SavedMove、纠偏容差或网络平滑倍率。普通非传送移动不牵引模拟刚体，物理/动画仍在既有 PrePhysics 链更新目标；明确传送保持原语义。细节见[Ragdoll 诊断](ragdoll.md#诊断入口)。

- 默认 PhysicalAnimation 的接入边界：`GetAutonomousSmoothingMesh` 原先用 `IsAnySimulatingPhysics()` 排除整个 Mesh，开启任意逐体模拟后会直接关闭拥有者纠偏的视觉平滑；这不等于 CMC 预测或 SavedMove 重放停止。现允许组件保持 `ComponentTransformIsKinematic` 的逐体模拟，真正由模拟反写组件的 Mesh 仍排除。纯动画维持移动 Tick 后应用补偿；默认身体则由 Ragdoll 协调器 PostPhysics 在物理混合/采样后调用 `FinalizeAutonomousMeshSmoothing`，可见 Part 依赖该协调器再复制姿势。下一帧 CMC 移动前撤销补偿，沿用原有 SkipPhysicsUpdate，不改变物理刚体/控制目标和预测协议，共享下述普通移动平滑策略；同帧不重复叠加。此阶段扩展尚需构建后的自主代理联机回归，不能只因纯动画路径正常就宣称物理路径平滑已验证。
- 拥有者纠偏时胶囊立即采用权威位置和速度，再重放 SavedMove。模拟代理插值参数不控制这条链。CMC 仅在本地自主代理的普通地面/下落移动中，以首个已接受纠偏前到重放后的**净位移**补偿网格。净纠偏有限且不超过200 cm时，反向补偿完整三维分量，累计表现偏移最多200 cm；原先超过40 cm就清空补偿的硬切已移除。当前表现偏移在40 cm以内仍用0.05秒时间常数，40～200 cm连续增至0.1秒，避免中等纠偏在一帧内直接回拉。超过200 cm的纠偏仍清空表现补偿，不改变权威位置、速度和SavedMove重放。移动 Tick 前撤销、后应用；第三人称相机通过 GetAutonomousCorrectionOffset 读取同一三维偏移，接在相对视点过渡之后，不另养纠偏历史。瞬移、Root Motion、Ragdoll、网格更换和停用清理。
- Play As Client 即使未开 Network Emulation 也会纠偏。先用 `p.NetShowCorrections 1` 与 `IMG.Movement.NetDiagnostics 1` 对照历史误差、权威响应和 `[AutonomousMeshCorrection]` 的 PostReplayDelta/MeshOffset；历史位置差为零仍可能修正速度。`WithinLimit/Limit`区分距离硬切，`AutonomousMeshCorrectionSkipped`记录Mesh门槛、移动模式和RootMotion纠偏分支；普通移动的 Mesh 与第三人称相机现在消费同一 XYZ 补偿；视觉连续性仍受碰撞与专用模式接管边界约束，不能将代码接入当作运行验证。表现更顺不等于纠偏次数减少，持续回拉仍需对照两端模拟。级别 2 对照 Predict/Authority/Replay 的限速、力度、摩擦和制动。用 `IMG.Movement.AutonomousMeshSmoothing 0` 做 Mesh 和相机共享补偿的开关对照。单机也急刹时先查超速制动，两端分歧时查 Move 输入与时序，不靠放宽误差掩盖。 配对VelocityStep须同时区分PIE/Actor、会话/录制批次、Move时间戳、Stage和Dt，不能混用重开PIE后的同名角色或合并步长；一个Move出现多条VelocityStep时按顺序比较整组子步，不能只保留最后一条。速度相关曲线会随已存在的速度误差产生MaxAccel/Friction差异；只有同一历史输入和起始状态对齐后才能据此判定规则不同。普通移动采样与Custom入场/恢复分别判断，不能把恢复的竖直重定位归因于普通平面平滑门槛。
- 模式切换先对照同一角色和Move的[MovementMode]（From/To/自定义子模式、Packed、Client/Authority/Replay）与VelocityStep、Correction；该日志随IMG.Movement.NetDiagnostics >= 1开启。本地非Move回调的时间戳只是当前预测时间，不能单凭它认定精确事件所属Move。原生SavedMove已禁止跨模式变化合并，并把起止模式变化列为重要Move，不重复维护模式历史。不能因为当前客户端模式不同于历史服务器纠偏就一律丢弃，否则会掩盖真实落地/碰撞分歧；Swimming/Flying/None/Custom的显式切换仍须由对应权威玩法和重放来源接合。
- `LogIMGLocomotion` 默认输出 ASC/Set 等待、就绪和四项速度。权威端在 ASC 配对后缺 Set 或 Set 变更后失去 Set、Hero 在 BeginPlay 缺方向曲线、移动上下文或参数无效时直接记 Warning。客户端等待 Set 复制记 Log。用 `Log LogIMGLocomotion Verbose` 查看 GameplayReady、Set 变更排队和解绑。提供者冲突或 Packed RPC 未启用见 `LogIMGMovementNet`。

## 参数记录与姿态头文件

- **普通移动网络参数与蓝图核对（2026-11-29）。** 编辑器只读查询确认 `B_Hero_Mannequin` 的 `CharMoveComp` 与原生 `IMGCharacterMovementComponent` 网络默认值一致：普通/大纠偏最小发送间隔 0.1/0.05 秒，大纠偏距离 15 cm，模拟代理位置/旋转平滑时间 0.1/0.05 秒，Max/NoSmooth 距离 256/384 cm，IgnoreClientMovementErrorChecksAndCorrection 与 ServerAcceptClientAuthoritativePosition 均关闭；`B_Hero_ShooterMannequin` 的纠偏间隔、15 cm 分类距离及两个权限开关也一致。这是查询时的类默认值，不代表任意 PIE 实例或运行时赋值均已核对。自主代理 Mesh 的 40/200 cm、0.05～0.1 秒策略是 `_Smoothing.cpp` 常量，不受上述蓝图字段覆盖。
- **CMC 面板值不等于 Locomotion 接管值。** `B_Hero_Mannequin` 的 CMC 默认加速度/摩擦/制动为 500/5/2048；角色上的 `AC_Hero_Locomotion` 模板基础值为 800/2/800，配置了 `Curve_StrafeSpeedMap`，地面/空中 Yaw 旋转率为 -1/720。实际模拟由 `CalculateMovementParameters` 按每 Move 上下文、步态、方向、速度与落地标志派生；`AC_Hero_Locomotion.EventGraph` 已调用 PreCMC 父实现，后续仅同步动画输入与步态，没有在该链重复设置 CMC 参数。
- **位置容差与纠偏频率分开。** 本地 UE 5.8.4 的 `GameNetworkManager` 是 `UCLASS(config=Game)`，`BaseGame.ini` 中 `MAXPOSITIONERRORSQUARED=3` 对应约 1.73 cm；项目 `Config` 与 `Saved/Config` 未发现覆盖。项目级持久覆盖应写 `Config/DefaultGame.ini` 的 `[/Script/Engine.GameNetworkManager]`，不是 CMC 蓝图字段。引擎 `ServerExceedsAllowablePositionError` 先检查打包移动模式，再检查位置平方差；15 cm 仅区分大纠偏以选择发送间隔。项目 `ServerMoveHandleClientError` 还会在上下文与实际参数指纹同时不符时强制权威回填，放宽位置容差不会取消该分支。
- **普通 Locomotion 的项目容差。** CMC 在 `_Network.cpp` 覆写 `ServerExceedsAllowablePositionError`：当已应用本次 Move 时间戳对应的普通地面/下落规则、两端打包模式相同，且不处于 Ragdoll、动画/Source Root Motion、组件物理模拟或两端动态基座时，允许 5 cm 以内的三维位置差。该值为 C++ 常量 `IMGMovementNet::LocomotionPositionErrorTolerance`，蓝图无同名序列化覆盖。其他情况调用原生实现；当前全局配置下普通移动的距离门槛因此由约 1.73 cm 放宽至 5 cm，若以后全局容差更大仍遵循原生更大值。服务端保留自身位置，不采纳客户端位置；强制纠偏、0.1/0.05 秒发送间隔、15 cm 大纠偏分类、SavedMove 协议和模拟代理平滑保持原链。5 cm 是本工程试调值，实际丢包转弯效果待联机验证。
- **调参资料边界。** [Epic 的 CMC 最佳实践](https://dev.epicgames.com/community/learning/tutorials/ywD1/unreal-engine-best-practices-for-networked-movement-abilities)讨论按玩法增加位置容差及其大幅回拉风险；文中 2500（50 cm）是展示误差积累的演示值，不是本工程推荐。自主代理应区分容差、发送间隔与表现补偿，不能用模拟代理 SmoothDistance 代替拥有者纠偏策略。`p.NetShowCorrections` 在引擎 `CharacterMovementComponent.cpp` 的客户端分支绘制红色历史预测位置、绿色权威位置；黄色表示该历史位置差近零，仍可能更新速度，胶囊数量不能直接当作可见回拉次数。当前小转弯的具体触发原因仍须同次会话日志验证。

- 普通地面/空中补发的根运动门槛须按精确类型读取：`FSavedMove_Character::RootMotionMovement` 是 `Animation/AnimationAsset.h` 的 `FRootMotionMovementParams`，使用公开字段 `bHasRootMotion`，没有 `HasRootMotion()` 方法；Montage 和 RootMotionSource 的门槛仍分别检查。
- IMGMovementSimulationContext.h 的 FMovementSimulationParameter 将 Value 和本地 Revision 合在一个数组元素中；规则参数只序列化数值，本地修订号从 ACK SavedMove 同下标记录恢复。Move Response 上下文另传有界 SimulationState；客户端不上传落地状态作为权威。此响应格式要求客户端与服务端一起重新编译并重启，不能混用旧格式。HasSameParameters/指纹只比较规则输入，不比较模拟状态；CMC 不解释数组数值的玩法含义。诊断级别 2 的 VelocityStep.State0 记录本次速度步使用的首项模拟状态，Hero 中即 Move 起始/落地后的剩余制动时间。
- EIMGStance 声明在 IMGStance.h，Character.h 不再为枚举包含完整 CMC 头；使用 CMC 实现接口的 cpp 显式包含组件头。
