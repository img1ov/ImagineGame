# 运行时服务与外围生命周期

本页记录通用音频、表现、输入、重放和系统设施；玩法决策仍归来源。[Gameplay](gameplay.md) 管装配与激活，[UI 与设置](ui-settings.md) 管控件和配置消费。

## 音频与数值表现

- `IMGNumberPopComponent_MeshText::LiveComponents` 保存受 GC 跟踪的 PoolMesh 键，回收时重新查 PooledComponentMap，不跨帧保存 Map 元素地址；按实际 ReleaseTime 回收并重设最早计时器，支持运行中调整寿命。MeshText/NiagaraText 在 EndPlay 销毁自行创建的表现组件，MeshText 同时释放计时器和池。Niagara 请求先验证 Style/Asset/World，并过滤远端 Controller；MeshText 校验寿命、材质指针和参数数组边界。
- 音频 Subsystem 排除专服、读取运行中 SettingsLocal、只接有效 Submix/效果链；ContextEffects 过滤专服并清理已结束表现。MeshText 材质参数名以 DigitMaterialBindings 的单条记录保存位置、缩放/旋转和时长。

## 输入、重放与全局订阅

- InputModifier 用 TWeakFieldPtr<const FDoubleProperty> 缓存并复核字段名称/所属类；DeadZone 的上下限有有限性及正范围保护。PlayerInput 延迟标记只接 IE_Pressed，设置订阅在 BeginDestroy 释放。
- Replay 查询异步节点向 GameInstance 注册并在完成后释放；回放清理只接受正保留数量，枚举/删除失败及对象失效释放本方任务状态。Hotfix/本地玩家/Cheat CDO 的全局委托和 Ticker 按生命周期解绑。

## 系统与网络设施

- 调试加密 CVar/硬编码密钥只在非 Shipping 构建存在；Shipping 请求返回失败。DTLS 证书/指纹读取失败不能被成功结果覆盖。复制图的 Debugger 为弱引用，空频率桶和丢失 StreamingLevel 表项有守卫。
- 资产缓存 Dump 与写入共用 LoadedAssetsCritical；启动进度权重总量防零，子进度节流计算为 Now - LastUpdate；ActorUtilities 从引擎解析真实 World 上下文。
