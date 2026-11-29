# 镜头模式、视点与构图

相关主题：[镜头碰撞](camera-collision.md) · [镜头反馈](camera-shake.md) · [动画与骨盆曲线](animation.md)。

## 调用链与职责

- 普通本地自主代理的网络纠偏表现来自 CMC 的单一三维偏移 `GetAutonomousCorrectionOffset`，与 Mesh 共用重放后的净位移补偿及衰减状态。TPS 在 UpdateViewpoint 的胶囊相对眼高过渡之后、位置 Lag/Framing/碰撞之前加该偏移，避免权威胶囊跳变经相对视点弹簧再次引入。相机不另存纠偏状态、不采 Mesh 骨骼或改 Pawn 标准视点；传送、Root Motion 纠偏、Ragdoll 和无效 Mesh 仍遵守 CMC 门槛，模拟代理保留原网络表现。碰撞锚点仍来自真实角色几何，碰撞约束可以优先于视觉连续性；此接入尚需坡边/台阶的联机运行验证。
- Hero.DetermineCameraMode 选择能力覆盖或 PawnData.DefaultCameraMode，CameraComponent 回退 Default；CameraModeStack 更新/混合，CameraComponent 输出视图。TPS 顺序为 Pawn 标准视点 → 相对视点过渡 → 位置 Lag/骨盆补偿 → Framing 基础枢轴/轨道/可选焦点 → 碰撞请求；Component 在栈混合及单帧FOV偏移后统一推进/叠加 Shake，再防穿墙，再修正离轴后的 LookAt，最后按实际朝向扫描近裁面。旋转误差使用本模式 FOV、UE 投影及分屏尺寸，不按栈混合或后续特效重算；无本地目标 Controller/视口时按相机 AspectRatio 回退。
- `Camera/IMGCameraDamping.h/.cpp` 为项目相机阻尼库，合并标量/FVector 弹簧核、`FIMGCameraLocationDampingState` 的位置 Lag 与既有 `FIMGCameraRotationDamping*` 类型；保留反射类型名及 CameraMode 属性名/默认值。`IMGCameraShake.h/.cpp` 独立提供振荡/包络。各 CameraMode 按需持有本方数值状态；位置、旋转、骨盆及不同 Mode 不共享历史。阻尼依赖从 Mode 指向算法库，Shake 依赖从 Component 经原生适配指向算法库，数值层不查 World、角色、动画、Controller、GAS 或视口，不自行 Tick/复制。新增效果的可复用运算/数值状态扩展相机算法层；模式的采样/构图归 Mode，通用 Shake 的来源/调度/数值边界见 [Shake 调度与旋转阻尼职责](camera-shake.md)。不向 ABP、CMC 或 Mesh 写回。
- View.ControlRotation 保留原始期望朝向，阻尼/Shake 只改表现。武器和 AimAssistInputModifier 仍取最终玩家视点，因而受镜头表现影响。
- 栈首索引0是当前目标模式，`GetBlendInfo` 返回其 Tag/权重，供武器 ADS 散布消费；无栈、停用或未注册时返回空 Tag/0。模式缓存复用实例；抽象/过时类由 Component 回退 Default。Stack.ResetInterpolation递增StackRevision，保证退出回调中重置活跃模式时当前样本也会失效。采样或混合回调中发生停用、结构变化或显式重置时丢弃该次未完成样本，模式移出先提交数组变化再通知退出，避免回调重入破坏遍历。
- 输出覆盖边界：这里的“混合后碰撞”指本工程 CameraModeStack。UE `PlayerCameraManager.cpp::UpdateViewTarget` 在 Component 返回后应用原生 CameraModifier，`DoUpdateCamera` 随后还可混合不同 ViewTarget Actor；任意原生 Modifier/跨 Actor 转场的最终路径不在本求解范围。需要防穿墙的本工程位移/旋转/FOV效果须在 Component.ResolveCollision 前完成；Shake 已集中到 Component，当前职责见 [Shake 调度与旋转阻尼职责](camera-shake.md)。不能将当前实现描述为所有原生相机输出的统一末端约束。

## 编辑器相机预览

- UE 5.8 的关卡视口在 `LevelEditorViewport.cpp::FindViewComponentForActor` 用零 DeltaTime 调用活跃组件的 `GetEditorPreviewInfo`。`CameraComponent.cpp::GetEditorPreviewInfo` 再虚调用 `GetCameraView`。Sequencer 的 `MovieSceneCameraCutViewportPreviewer.cpp::FCameraCutViewportPreviewerTarget::Get` 和 `ThumbnailCaptureUtils_CameraCuts.cpp::CaptureThumbnail` 直接调用 `GetCameraView`。
- `IMGCameraComponent.cpp::OnRegister` 在编辑器世界也可创建并激活模式栈。`GetCameraView` 对空 World 或 `!IsGameWorld()` 在处理任何 gameplay 相机状态前直接返回原生组件视图。关卡选中预览、Sequencer 切镜混合预览和缩略图采样在这些世界走同一分支。UE 的 `IsGameWorld()` 包含 PIE，游戏世界仍按组件注册、激活、目标及生命周期检查使用原有模式栈。
- `IMGCameraMode.cpp::GetCameraModeInstance` 将模式 Outer 设为相机组件，`UIMGCameraMode::GetWorld` 从该组件取 World。UE `ActorComponent.h::GetWorld` 优先取注册时的 `WorldPrivate`，无缓存时按 `ActorComponent.cpp::GetWorld_Uncached` 查 Owner 的 World，再尝试直接 Outer。IMG 的第三人称模式生成碰撞请求，由 `IMGCameraComponent.cpp::ResolveCollision` 检查 World 非空且 Target、Anchor 同世界后才扫掠、读取调试时间及扫描近裁面。`GetCameraView` 内的构图调试有 World 检查。由 PlayerCameraManager 调用的 `DrawDebug` 也在读取 World 时间前判空。
- 本地 Lyra 对照中，`LyraCameraMode_ThirdPerson.cpp::PreventCameraPenetration` 在扫掠后直接读取 World 时间。UE `WorldCollision.cpp::SweepSingleByChannel` 可将 `this` 传入 `GeomSweepSingle`，`SceneQuery.cpp::TSceneCastCommon` 对空 World 提前返回。该路径可解释报告中的故障顺序，崩溃实例的组件缓存、Owner 和绑定状态仍需现场证据。

## 轨道构图与 GTA 对照

- 已验证：Lyra `LyraCameraMode_ThirdPerson.cpp::UpdateView` 为 Pivot＋Rotation×PitchCurveXYZ，View.Rotation直接取PivotRotation；本工程原轨道沿用该式，换阻尼/碰撞 helper 不等于换了轨道模型。GTA `ThirdPersonCamera.cpp::Update` 则分别维护 BasePivot、OrbitPivot、OrbitDistance、BaseFront/OrbitFront，先 `UpdatePivotPosition` 再 `cameraPosition=Pivot-OrbitFront*Distance`，碰撞后 `UpdateLookAt/UpdateRoll`。`UpdatePivotPosition` 仍用完整轨道矩阵旋转 camera-relative 的肩位/高度，因此“GTA只转Yaw”不成立；固定枢轴/距离/偏移且无附加策略时，拆式与原整向量旋转可代数等价，不能只改变量名就宣称改善。
- 已实现：用户确认的 `Camera/IMGCameraFraming.h/.cpp` 为纯数值构图库，仅依赖 Core，无 World/Character/Controller/GAS、查询、Tick或持久状态。TPS 采样标准视点和目标Rotation；BasePivotLocalOffset 乘完整目标矩阵，BasePivotHeight 默认沿世界Up、bUseTargetUpForPivotHeight可改目标Up；OrbitPivot 再沿 camera-right肩位及camera-up高度偏移，镜头沿轨道Forward退 OrbitDistance。基础高度、camera-relative高度和距离职责独立，`OrbitPitchOffset` 只改表现轨道不写控制朝向。采用 GTA 的职责与坐标空间语义，同时保留本工程标准 Pawn 视点输入。
- 构图库与配置入口：FIMGCameraFramingSettings仍是数值库输入，不再作为TPS的整组可编辑属性暴露。TPS只从TargetOffset曲线生成OrbitDistance=-X、ShoulderOffset=Y、CameraVerticalOffset=Z；BasePivotLocalOffset/BasePivotHeight/OrbitPitchOffset为0，不叠加第二份偏移。无显式焦点、Roll为0且值在安全范围时，构图等式为Anchor+OrbitRotation.RotateVector(X,Y,Z)。OrbitDistance允许0及负值，保证X为0或正值不被强制改成后退1cm；数值库仍限制距离±10000cm、肩位/高度±1000cm。PostCollisionLookAtWeight=0.625、MinFocusDistance=50cm、OffAxisTolerance=1cm作为TPS高级策略单独配置；不再暴露第二组距离、肩位、支点高度或轨道倾角字段。
- Offset配置合同：恢复同名同类型TargetOffsetCurve（UCurveVector）、bUseRuntimeFloatCurves（默认false）、TargetOffsetX/Y/Z（FRuntimeFloatCurve）。输入为限幅/旋转阻尼后的轨道Pitch（度），输出为完整相机局部XYZ（cm），不是叠加调整量；负X在后方、正Y朝camera-right、正Z朝camera-up。关闭Runtime开关且Vector资产有效时只用该资产，否则回退XYZ曲线。已有CurveVector可重新指定到TargetOffsetCurve，不转换键值；未检查Content，不能保证蓝图此前丢失的属性引用自动恢复。四条AdjustmentCurve、bUseFramingCurves及其叠加分支已移除；碰撞、阻尼、模式混合及可选焦点算法保留。
- 默认Offset：TPS内联XYZ在-70°/0°/45°均为(-300,30,0)cm，Cubic/Auto切线；普通Default覆盖为(-300,0,-50)cm。普通模式的-50现在沿camera-up，符合完整Offset语义，不再是额外世界Up高度；修改Pitch范围不自动重排曲线键。Vector资产缺失时仍可用该内联预设；无效/空内联数据或非有限输出回退通道安全预设(-300,30,0)，Vector非有限结果回退整向量安全预设。此缺资产保底有别于Lyra空资产留在Pivot的原行为。
- 运行时预览合同：偏移字段均EditDefaultsOnly；EvaluateFramingSettings每次从当前模式类CDO读取开关、Vector资产及XYZ曲线，避免缓存模式实例键值未同步。Vector直接GetVectorValue；Runtime各通道按引擎CurveFloat.cpp.GetRichCurveConst规则优先用ExternalCurve（UCurveFloat），清空后回到内联键。编辑当前相机蓝图Class Defaults或绑定的曲线资产，不对运行实例曲线单独覆盖；不缓存RichCurve指针，不新增Tick/委托/计时器或复制状态。资产由反射属性持有，更换/清空下一次采样读取当前来源。编辑器/PIE预览仍须实际验证，源码路径不等于运行验收。
- 曲线能力边界：GTA常规ThirdPerson/ThirdPersonAim/PedAim主链未发现Lyra式Pitch→XYZ资源曲线消费；本工程仅以该入口复用用户已有偏移资产，不宣称其为GTA原有配置。GTA的ComputeOrbitRelativePivotOffset使用包围盒高度/宽度和Pitch计算越顶高度，ComputeDesiredOrbitDistanceLimits结合包围盒、FootRoom与FOV求距离；这些自适应规则仍未接入，单按Pitch采样不能跨体型/FOV/环境自动等效。动画IK曲线/Shake包络属其他职责。FIMGPenetrationAvoidanceFeeler反射头仍已删除，不因恢复偏移字段恢复旧碰撞分支。
- 最终朝向：未指定焦点且只沿原Root→镜头轴收近时保持原朝向；离轴位移超过可配OffAxisTolerance（默认1 cm）时，根据Root/OrbitPivot与前后距离比例构造LookAt，再以PostCollisionLookAtWeight修正当前表现朝向。可选 `GetFramingFocusPoint` 蓝图事件逐次提供显式世界焦点，默认关闭，无隐式锁敌/寻敌射线；距BasePivot或镜头不足MinFocusDistance（默认50 cm）或无效的焦点回退自由视图；有效焦点先按asin(肩位/距离)、asin(高度/距离)补偿轨道偏角，再求最终朝向，输入控制朝向不被覆盖。焦点启用权重随Mode混合，碰撞后纠偏保留本次视觉偏移、移除与显式焦点冲突的碰撞自动绕转；最终Pitch仍限幅，ControlRotation不回写修正值。Frame几何随ModeView混合，Component只在碰撞后修正一次、再扫描NearClip；模式更新中回调失效沿既有修订号丢弃整个样本。
- 已验证的 GTA 扩展：`UpdateBasePivotPosition` 分开宿主局部锚点/世界或宿主Up高度；`ComputeDesiredOrbitDistanceLimits` 结合包围盒、基础FOV和FootRoom形成距离范围；`ComputeOrbitRelativePivotOffset` 可按当前Pitch增加越过包围盒的高度（schema BlendLevel默认0）；`ThirdPersonAimCamera::ComputeOrbitOrientation` 在锁定分支补偿肩位/高度造成的目标偏角，`ComputeBaseLookAtFront` 混合自由瞄准与目标方向，`ComputeLookAroundOrientationOffsets` 按FOV缩放输入。并非每个第三人称镜头统一套用 LookAtDampingHelper，它的确认消费者仍主要是Hint/CinematicMounted。
- 边界：未迁入GTA的包围盒FootRoom自动取景、宿主自动跟随/回中、目标锁定、鼠标/手柄输入系统、切镜首帧射线重对焦或GameplayDirector。`ReorientCameraToPreviousAimDirection` 仅在满足首帧/Ped等条件时沿前次瞄准方向进行最长50 m的武器类型LineTest，不是所有镜头每帧都自动找焦点。需要这些玩法时由其所有者采样并通过配置/焦点入口接合，不让纯构图库反查其他模块。
- GTA Debug 入口：`ThirdPersonCamera.cpp::DebugRender` 在选中镜头时画宿主轴、BaseAttach/BasePivot/Pivot/CollisionOrigin/Root/LookAt；`Collision.cpp` 的性能页分别记录阻尼距离、推出增量、最终距离与期望/实际回补。本工程用对应枢轴绘制、阶段距离及有界查询证据替代其BANK/DebugScene/Profiler依赖；本次未接其对象工厂或全局共享查询暂存。

## 标准视点与姿态高度

- `IMGCameraMode::GetPivotLocation` 对所有 Pawn 统一调用 `GetPawnViewLocation()`，非 Pawn 回退 Actor 位置。UE `Pawn.cpp` 的默认实现为 `GetActorLocation() + FVector(0,0,BaseEyeHeight)`；`GetActorEyesViewPoint` 同样消费该入口。相机不再抵消站立/当前胶囊半高差，不读取蹲伏/匍匐配置或姿态枚举。
- 高度配置由 Character 持有：`BaseEyeHeight` 类默认值为站立眼高，`CrouchedEyeHeight` 为蹲伏眼高，`CrawledEyeHeight` 为匍匐眼高，均相对当前碰撞中心；胶囊 `CrouchedHalfHeight/CrawlHalfHeight` 另属 CMC 碰撞几何。原生蹲伏回调调用虚函数 `RecalculateBaseEyeHeight`；`AIMGCharacter` 覆盖该入口，仅在当前实际姿态为 Crawl 时采用 CrawledEyeHeight，其余交回 UE。匍匐开始/结束回调也走此入口，Controller.AcknowledgePossession 等引擎重算不会直接清掉仍有效的匍匐眼高。
- 姿态高度变化与胶囊中心移动仍共同形成标准视点；TPS.UpdateViewpoint先平滑标准视点相对当前移动参考点的偏移，再进入整体位置Lag。胶囊缩放造成的中心位移不再直接跳进镜头；实际根位移跟随参考点，关闭整体Lag也保留视点过渡。TPS 的 `CrouchOffsetBlendMultiplier`、姿态偏移/混合状态及更新函数已删除，不留兼容字段或重定向。骨盆曲线补偿只处理 FootPlacement 已施加的 IK 位移，独立于姿态眼高。
- Controller 是玩家视图查询入口，但不是姿态高度的存储者。UE `PlayerController.cpp::GetPlayerViewPoint` 在相机缓存有效时返回 PlayerCameraManager 的最终视图；不能在 CameraMode 内以该输出代替 Pawn 视点输入。CameraComponent 仍同步 ControlRotation，TPS 对 Controller 的读取用于切镜重置、视口投影与碰撞辅助，不用于决定姿态高度。
- Lyra 本地对照：`Source/LyraGame/Camera/LyraCameraMode.cpp::GetPivotLocation` 抵消胶囊半高变化；`LyraCameraMode_ThirdPerson.cpp::UpdateForTarget` 显式检查 IsCrouched，并平滑 CDO.CrouchedEyeHeight−CDO.BaseEyeHeight。该相机链没有 Crawl 分支。本工程按用户选择统一标准视点，不保留这一套站立基准与专用蹲伏补偿。
- 待验证：标准视点方案下的实际构图、快速 Stand/Crouch/Crawl 互切、低顶阻挡与网络纠偏表现须 PIE 验证；相较旧方案，相机枢轴会包含实际胶囊中心下降，不能按旧方案的站立基准解释眼高。未调查或迁移 Content 配置。

## 配置与蓝图合同

- TPS 原生ViewPitchMin/Max=-70°/45°（对应参考第三人称schema，可由蓝图覆盖）；普通原生 `IMGCameraMode_Default` 默认 FOV=80°、内联Offset=(-300,0,-50) cm，BlendTime=0.25秒、EaseInOut、指数2。进入某模式使用该目标模式的 BlendTime，退出瞄准回普通模式使用普通模式的 BlendTime；不存在独立的“瞄准退出时长”字段。派生蓝图的显式覆盖须由用户同步；不全局修改 UIMGCameraMode 的0.5秒基础默认值。
- 相机资产边界：Camera源码不按路径加载、自动修复或重新指定资产引用；Default仅提供数值曲线键，不构造/保存资产。DefaultEngine.ini已移除IMGCameraMode_ThirdPerson旧SocketHeightCompensation→Pelvis字段的10条PropertyRedirects（部分目标早已失效），相机偏移及姿态字段无兼容重定向。曲线、PawnData、Ability相机类由用户在蓝图明确指定；其他模块的CoreRedirects/引擎碰撞ProfileRedirects保留，不读取或修改Content。
- 用户以蓝图拓展TPS瞄准模式，不增加原生瞄准类。构图入口为Third Person.TargetOffsetCurve；使用已有CurveVector时关闭Use Runtime Float Curves并指定资产，XYZ沿相机局部轴解释，不再另配FramingSettings。也可开启Runtime开关编辑TargetOffsetX/Y/Z。CameraTypeTag配IMG.Weapon.SteadyAimingCamera；进入/退出由既有能力SetCameraMode/ClearCameraMode驱动，普通PawnData默认模式不指向瞄准蓝图。未写入资产或验证实际构图。
- GTA 瞄准 FOV 依据：`ThirdPersonAimCamera.cpp::ComputeDesiredFov` 消费 WeaponInfo.CameraFov 与精瞄倍率，`weapons/info/weaponinfo.psc` 的 CameraFov schema 默认45°、精瞄倍率1；`camera/viewports/Viewport.cpp` 将 Frame.Fov 传至 `rage/base/src/grcore/viewport.cpp::grcViewport::Perspective(float fovyDegrees,...)`，明确为垂直视角。UE 当前 FieldOfView 为水平角，16:9时45°垂直对应约72.73°水平（2*atan(tan(45°/2)*16/9)），不直接填45°；本工程建议73°为取整后的近似基线。实际武器/镜头实例可覆盖这些schema默认，肩位、距离和0.20/0.25秒过渡是本工程配置建议，不宣称为GTA实例原值；GTA的武器缩放k=300与精瞄混合k=100不能直接填入本工程以秒计的BlendTime。
- 位置 Lag 默认启用，使用 GTA 风格弹簧，XYZ 共用强度/阻尼。保留蓝图属性 `CameraLocationLagSpeed`（默认10），作为 sqrt(k) 的响应强度，实际 k=Speed²；不是 Hz，也不保证与旧 VInterpTo 相同的跟随曲线。新增 `CameraLagDampingRatio` 默认1、范围0至10，欠阻尼允许超调；Speed=0直达目标。`CameraLagMaxDistance` 仍以世界 cm 限制枢轴误差，0不限制，触及硬限距时清速度。
- Lag 数值状态/子步/限距封装在 `FIMGCameraLocationDampingState`，TPS 仅传入采样、现有配置与本帧直达请求。子步保留 `bUseCameraLagSubstepping` / `CameraLagMaxTimeStep`（默认开启、1/60秒、运行时最小1/200秒），从上一帧真实期望枢轴插值到本帧期望枢轴，均分时间推进弹簧，不从滞后输出构造目标轨迹。停用、重激活、CameraCut、目标/控制器变化清理位置/速度及目标采样历史；关闭、非法配置/时间或超出子步预算直达有效目标并清速度，无效目标清历史并返回上次有效滞后位置（未初始化时为零）。
- 视点过渡配置位于Third Person|Viewpoint：ViewpointSpringConstant=20（单位质量k，0直达）、ViewpointDampingRatio=1；复用FIMGCameraLocationDampingState和AdvanceSpring数值核，无额外Tick/复制/计时器。Character的Movement.UpdatedComponent为当前胶囊且bCrouchMaintainsBaseLocation为true时，Reference为沿Movement.GetGravityDirection偏移半高的胶囊底部；其余使用Root中心。UE的该标志默认Walking为true、其他模式false，本工程ResizeForCrawlTransition也读取它。参考规则/重力轴切换时用上一帧半高调用LocationDampingState.Rebase换算位置/前次目标，保留速度，不让参考系变更伪装成视点跳变；最终目标仍是GetPawnViewLocation，不回写角色眼高、不检查Crouch/Crawl Tag。状态归当前Mode，根组件更换、首次激活、停用/重激活、目标/Controller变化、CameraCut/显式Reset及异常时间清历史；站蹲/匍匐切换本身不触发Reset。当前期望参考点与相对偏移同时采样，连续反向切换承接当前过渡；碰撞几何仍可优先强制约束。k=20参考CameraMetadata.psc.m_FollowPedCrouchingBlendSpringConstant的schema量级，1沿用DampedSpring默认阻尼；本地未找到该schema字段实际消费，且本工程为标准视点适配，不宣称GTA姿态实现或发行版实例参数等同。showdebug camera显示Viewpoint误差与配置。
- Rotation Damping 默认关闭。旋转按 Yaw/Pitch 两轴执行目标角速度平滑 → 积分推进朝向 → 限制角度误差 → 弹簧收拢，继续使用 UE `FMath::SpringDamper` 两级公式；频率为 Hz，Roll 透传，MaxErrorFraction 限制相对各轴半 FOV 的误差，并在角度弹簧后再次限幅。保留最短角度路径、轴旁路和既有重置合同。
- 旋转优先沿现有结构调参，不因位置 Lag 的表现改善或同属算法库而统一替换弹簧核。UE 的临界/过阻尼分支保留完整速度状态，GTA 快照保留慢指数模式，两者启停/拖尾响应不同；k=(2πf)² 只对应单位质量下的频率/系数关系，不能保证参数或手感兼容。替换数值核须有明确响应需求，不能据结构相似认定表现一致。
- TPS 的 `Third Person|Pelvis Offset` 默认关闭，原生曲线名默认 `LegIK_PelvisDeltaZ`、骨骼 `pelvis`、SpringConstant=10、DampingRatio=1；资产输出及派生相机配置须同名，修改原生默认值不会重命名资产曲线。`UpdatePelvisOffset` 从目标 ACharacter 主 Mesh 的 `GetCurveValue(Name,0,Value)` 读取已求值的组件曲线（含 PostProcess/URO 混合），只消费世界 cm 的已加权高度差，不读取骨骼绝对高度、不再乘 IK 权重；骨骼名用于校验对应骨架。曲线缺失以0为目标渐退；关闭、无效来源/配置/数值立即清理，切换目标、Mesh/骨架、主 AnimInstance、曲线/骨骼名及 CameraCut 后首样本直达目标。相机只读已有姿势，不强制动画求值，不新增 Tick/复制或移动依赖。
- Lag/骨盆平滑共用 `IMGCameraDamping::AdvanceSpring`，按 GTA `camera/helpers/DampedSpring.cpp` 的单位质量 k/阻尼比公式：欠阻尼携带速度；临界/过阻尼沿用该快照只保留慢指数模式的近似，阻尼比1时响应约为 exp(-sqrt(k)·dt)，不是 UE 的 Hz 参数或完整临界阻尼解。k=0直达目标；已初始化时零步长不推进。骨盆来源校验/曲线采样与缓存留在 TPS，补偿同号加在位置 Lag 之后，并进入现有防穿墙；`showdebug camera` 显示 Lag 误差/速度/强度/阻尼及骨盆曲线/骨骼名与当前 cm 偏移。
- CameraShake 由独立定义和 CameraComponent 统一执行，模式仅配置接收倍率，入口与配置见 [镜头反馈](camera-shake.md)；不存在 ThirdPerson 的总开关/单套振荡配置或逐帧 Active 查询。

## 重置、调试与参考

- CameraComponent.ResetInterpolation/NotifyCameraCut 向所有在栈模式转发，下次完整视图更新消费，回调中的新请求留给下一次。组件 Activate/Deactivate、注册/注销与 BeginPlay/EndPlay 对称管理栈及输出状态，重复激活不重复通知；EndPlay 解绑模式选择，退出/注销回调不得重新激活。组件未注册、停用、目标失效、栈为空或 XR 时回退原生视图并清碰撞/FOV历史；连续引擎帧中断后再次采样先重置模式数值历史，避免未渲染的旧历史恢复。单帧FOV偏移按 GFrameCounter 归属和消费，跨帧未消费的值不累积。TPS 激活、目标/控制器变化或可观察到的 CameraCut 重置模式本地历史；输出碰撞按独立 Component 生命周期清理并查询当前几何；没有通知的瞬移须显式重置。
- 选择与外部接口：Hero.EndPlay 仅解除仍属于本 Hero 的选择委托并清本方能力覆盖；能力正常结束/取消沿既有 EndAbility→ClearCameraMode→Hero 的 SpecHandle 所有权检查清理，设置空模式同样只清该句柄的覆盖，不得清后来的其他能力覆盖。UI Camera 仅弱引用保存最近一次显式目标请求并转发原生 SetViewTarget/转场，没有持续优先级锁、空轮询或全局 HUD 调试订阅。相机不新增 RPC/复制状态；权威、自主/模拟目标的视图均读取本机当前 Pawn/Controller/几何，纠偏、远端引用晚到及实际构图仍需运行验证。
- 零步长不推进弹簧/振荡或求导，但仍应用轴旁路及 FOV/偏移上限；零时长包络阶段可立即完成。超过32/120秒时旋转清历史并直达目标；Shake 按长正帧推进包络/相位，不再用该阈值停止；无效输入/配置分别回退原朝向或零 Shake。位置 Lag 开启子步时最多32步，超出预算直达目标并清速度；零步长保留弹簧状态但刷新目标采样并应用限距。
- `showdebug camera` 在 CameraComponent 下查看 Shake 实例数、类型/分类、包络、幅度/频率倍率及单次/持续/释放状态。
- GTA 路径相对 `camera/`：`gameplay/follow/FollowPedCamera.cpp::UpdateRunningShake` 对照运动驱动；`helpers/{FrameShaker,Oscillator,Envelope}` 对照数值层；`base/BaseCamera.cpp` 对照 PostEffectFrame；`gameplay/GameplayDirector.cpp::RegisterExplosion` 复用同类 Shaker。`gameplay/aim/FirstPersonShooterCamera.cpp::UpdateFrameShakers` 的 FPS 头骨跟随尚未迁入。
- 旋转参考 `helpers/LookAtDampingHelper.cpp::Update`：角速度/角度两级弹簧与当前结构相近，已确认有 HintHelper 及 Cinematic Mounted/Tracking 调用，不能视为普通第三人称镜头统一采用的算法。`gameplay/follow/FollowCamera.cpp::ComputeOrbitOrientation` 的跟随及 PullAround 另有速度、输入与配置分支；GTA 镜头表现须沿实际消费者追踪，不能仅凭 `DampedSpring::UpdateAngular` 判定整条旋转链。

## 混合、Shake 与查询临时存储

- 视图 Rotation 与 Framing 使用四元数插值；ControlRotation 保留控制语义。Shake 类别权重在原 Map 原地更新。
- ResolveCollision 对最终含 Shake 的位置执行碰撞和近裁面检查；ResolveLookAt 使用扣除视觉 Shake 的几何参考，再叠回 Shake 旋转。骨盆补偿沿角色重力反方向。
- ThirdPerson 的查询/附着列表复用实例缓冲，BuildCollisionRequest 有重入守卫并在全部退出路径 Reset，裸查询指针不跨帧保留。附着树仍每次读取，避免缺少动态挂接失效通知时使用旧树。
- 投影不仅取决于 FOV/AspectRatio，还受 LocalPlayer、视口、轴约束及偏移等影响；不能只以 FOV/AspectRatio 建立缓存键。
