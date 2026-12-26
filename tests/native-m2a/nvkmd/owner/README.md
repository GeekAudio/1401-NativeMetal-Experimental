# NVKMD owner source map

Public export with closed policy and no machine identity. See the top-level BUILD.md for prerequisites.

| 私有文件 | r13 / M1 对应函数与行 | 此次采用的路径 |
| --- | --- | --- |
| `resources/prepare.py`、`resources/resources.c` | `nvkmd_nvrm_pdev.c:117,523,567,597,624,707,718`，`nvkmd_nvrm_dev.c:32`，`nvkmd_nvrm_mem.c:198,234–303`，`nvkmd_nvrm_va.c:142–151,287,377–383` | 构建时从校验过的原文件提取芯片判断、device/subdevice、架构与显存查询和物理分配、虚拟分配及 DMA 绑定参数。按实回的 class、范围、VA、映射跨度和代次登记 15 个 BO。PROGRAM 位于 LOCAL，保留未映射状态；应用可写角色走 GART。USERD 按 M1 非桌面进程的 BAR1 覆盖条件一次选定放置，分配错误即停止。关闭通用驱动的显存降级和延迟释放。 |
| `queue/build.py`、`queue/queue.c` | `nvkmd_nvrm_ctx.c:670–745` 的 GPFIFO 项、缓存尾包、信号量释放，`:792–801,840–848,874–926,937–961` 的受管理通道参数、绑定、token 和子对象，`:1141–1171` 的 G-SUB 提交 | 提取上述固定源码片段及对应类头。真实对象树限定为一个 TSG、一个 SYNC ctxshare、一个 GR 通道，其下建立配对 copy、2D、3D、M2MF、compute 对象。采用 GA102 正常分支，去掉裸通道、替代引擎、Vulkan 初始化提交、动态策略、额外发布者和重试。只保留固定短计算所需初始化，此次没有移入完整 Vulkan 队列、原驱动可选的预占配置或 Z-cull 配置。 |
| `transport/transport.c`、`transport/objects.inc`、`transport/mappings.inc` | M1 `endpoint.inc:14–55,88–101` 和 `nvrm_xnu.c:122–171,374–431` 的端点、fd、映射与连接约定，`nvRmApi.c:40–140,174–307` 的 RM 报文。双控制取自 `70b6341b:tests/native-commands/retirement/control_pair.c:8–56`，宿主返回语义参考 `b3111c32:tests/native-commands/r13-lifecycle/checked_return.inc`。 | 这一层是针对原接口写的私有受检适配。每次请求在 owner 已拥有的真实连接上执行，检查 IOKit 返回、独立回复长度、对象身份和相应 RM 状态。仅打开固定 NVAccel。控制节点和设备节点各持一条专属连接，每份 CPU 映射另持一条。保留合法的 r13 token 映射/解映射语义。去掉原版的连接池、共享映射连接和吞错行为；逐一检查实际 IOServiceClose 及 fd close。原版 `nvRmApiControl` 会将正 errno 与零初始化状态混淆，不能用于签发回执。 |
| `owner.c` | 新的私有 ABI 适配，接口见 `native/m2a/nvkmd/managed.h` | 在一个锁下序列化固定端点的单次请求。保持同一代和同一份资源清单，外部传入的视图必须与 owner 的记录一致。首次不确定返回锁定失败，拒绝后续提交、释放和成功回调。 |
