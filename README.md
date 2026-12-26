# 1401 NativeMetal Experimental

**实验源码，仅供离线研究。没有可安装的驱动。**

**Experimental source for offline study. No installable driver is provided.**

## 中文

本仓库提取了固定 [GeekAudio r13](https://github.com/GeekAudio/nvidia-macos-driver/tree/28037681da3f59ad98d42c9d94cee1f295d70c6c) 上的 GA102 实验。它展示如何从 Metal 的 AIR 构建 Mesa NIR，用 NAK 生成 SM86 机器码，以及如何将固定计算任务接到受管理的原生队列接口。

| 阶段 | 已有证据 | 边界 |
|---|---|---|
| M1 | 计算、顶点、片元三个固定入口有离线编译结果。在 RTX 3080 上，私有标准 NVK 桥接曾完成一次 `c_main` 提交，64 个整数、完整 768 B 缓冲及保护区通过 | 该次使用 Vulkan/NVK，系统组件混装。没有原生图形实测或纯 r13 性能对照 |
| M2a | 原生 Metal 到受管理 NVKMD 的计算和复制路径完成静态链接 | 未装载或执行。公开版移除机器身份和私有收据，固定 `allow_device=false`、`submit=false` |
| M2b | 现有释放回执不能证明异常退出后旧 DMA 已停止 | 单卡裸机与 VFIO 均为 **NO-GO**。没有长期稳定性、桌面收益或性能数据 |

仓库不含硬件启动器、安装包、签名、固件、编译后着色器或现场原始记录。请勿安装、加载、用于日常桌面或据此推断整个 Metal 已绕过 Vulkan。

## English

This independent source snapshot explores AIR → NIR → NAK on GA102 and a managed, native compute-and-copy path derived from r13. Three fixed shader stages compiled offline. One private **standard NVK / Vulkan** compute dispatch on an RTX 3080 returned all 64 expected integers with intact guards. The installed components were mixed.

The native M2a path reached a static link only. This public variant embeds a disabled profile and no device identity. No native GPU execution, end-to-end rendering, stability run or performance improvement is claimed. Abnormal teardown cannot prove DMA retirement. M2b, single-GPU bare metal and VFIO remain **NO-GO**. Do not install or load these artifacts.

## 离线入口 · Offline entry

```sh
python3 -B tests/native-metal-v1/fixture.py
```

仅核对源码与预期输出摘要，纯 Python，不访问 GPU。The command checks source and golden-vector hashes without a GPU or SDK.

[构建与范围 · Build and scope](BUILD.md) · [来源与署名 · Notices](NOTICE) · [许可 · License](LICENSE)

本项目基于 PolyForm Noncommercial 1.0.0 许可的 r13，第三方组件保留各自条款。This is a noncommercial research export. See the individual third-party terms. No upstream contribution or endorsement is implied.
