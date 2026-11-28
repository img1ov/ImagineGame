# UI 与玩家设置

相关主题：[Gameplay 生命周期](gameplay.md) · [装备通知](equipment.md) · [武器反馈](weapons.md) · [音频与运行时服务](runtime-services.md)。

## 控件、指标与性能图

- `IMGPerformanceStatSubsystem` 的采样缓存为独立共享对象，Tracker 建立时预建全部 Stat 的环形缓存，GetCachedStatData 返回只读共享引用；Slate 只持弱引用并在绘制时 Pin，Map 扩容不影响地址，Tracker 释放后图表停止取样。Subsystem 的 Tracker 空值、UMG/Slate 未建立及图表无效 Y 上限均有守卫，绘制点数组由每个 Slate 实例复用。
- `UIMGPerfStatGraph` 在 UObject 控件侧保留颜色、Y 上限、缩放和采样弱引用，RebuildWidget 恢复到新 Slate；Slate 未建立时调用 setter 不丢失设置。父 `UIMGPerfStatWidgetBase` 保留最近一次 UpdateGraphData 的缩放，NativeConstruct 不覆盖蓝图 Construct 已指定的比例；NativeDestruct 清采样引用与 Subsystem 缓存，再交给原生/蓝图 Destruct。
- UI 可订阅快捷栏 SlotsChanged/ActiveIndexChanged、生命/死亡委托；装弹提供开始/结束事件，自动重生提供可配置消息 Tag。
- Weapon UI 按 Pawn 身份缓存装备组件并通知卸枪，命中控件按 Controller 缓存 WeaponState；不在 Slate 绘制中查组件或复制命中列表。ActorCanvas 使用投影 Z 深度、复用排序缓冲、注册式移除描述符并让 IndicatorPool 参与 GC。

## 前端与委托生命周期

- Frontend EndPlay 取消屏幕加载与 ControlFlow，退订用户/会话/Experience；回调检查退出状态，缺布局继续流程。HUD/Input/Button 绑定按 Construct/Destruct 或 Activated/Deactivated 成对管理，触摸控件销毁释放模拟输入。
- GameSettings.UGameSettingDetailView 通过 HandleCurrentSettingChanged 订阅当前 Setting 的变化并刷新描述/动态详情；DLC Registry 定时变更沿同一路径，不另轮询。
- 切换/清空 Setting、NativeDestruct 时退订；NativeConstruct 保留当前选中项并重建详情/扩展。切换、清空、关闭、释放 Slate 均取消并清空扩展异步句柄；完成/装配回调复核当前 Setting，避免旧请求或重入回填过期控件。

## 设置配置与应用

- SettingsLocal 是进程级 GameUserSettings，不以 Outer 查 LocalPlayer；ControllerPlatform 应用于现存 GameInstance 的本地玩家，并在 LocalPlayer 绑定 Controller 时补齐。移动画质阈值保持升序存储、逆序查询；总体画质限制与分辨率限制分开，分辨率重映射守卫无上限/零范围。
- SettingsLocal_Audio.cpp 承载音频设置和总线加载；Video 初始化按显示/画面/画质/高级设置分阶段。音频/表现资源的加载与退出见 [运行时服务](runtime-services.md)。
- SettingsShared 的 CDO 不订阅 Culture；BeginDestroy 退订，ApplySettings 补色盲及手柄 API，Slate 未初始化时不访问渲染器。Brightness 使用 DisplayGamma，取消恢复进入前值；SafeZone/HDR/Button/音频设备通知和 DLC Ticker 各按所属生命周期释放。
