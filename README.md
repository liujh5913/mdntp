[English](README-en.md) | [繁體中文](README-Hant.md) | 简体中文

# MDNTP - Modern NTP for Windows

**项目已停止开发**

---

## 现状

这个项目最初的目标是打造一个 **Chrony for Windows** —— 一款基于Windows平台的高精度NTP时间同步客户端。市面上至今仍缺乏类似Chrony的高质量NTP解决方案，而Windows自带的时间服务精度有限。

然而，经过一段时间的探索和实现，我发现这个目标比预想中要困难得多。Windows系统在时钟调整、高精度时间戳获取等方面存在诸多限制，难以实现真正的微秒级精度同步。

**因此，我决定正式宣布：MDNTP项目停止开发。**

---

## 关于代码

项目中包含了一些基础实现：

- NTP协议通信模块
- 时钟调整模块（支持Step/Slew模式）
- 源管理模块
- Windows服务框架
- 配置管理模块

这些代码可能对想要开发类似项目的人有参考价值。

---

## 为什么放弃

主要原因包括：

1. **Windows API限制**：虽然Windows提供了`SetSystemTimeAdjustmentPrecise`等API，但实际精度远不如Linux系统
2. **网络时间戳精度**：Windows缺乏硬件时间戳支持，软件时间戳精度有限
3. **复杂性**：实现一个真正可靠的高精度NTP客户端需要大量的工程工作和测试
4. **时间与精力**：作为个人项目，难以持续投入足够的资源

---

## 许可证

本项目采用 **MIT License** 开源。

如果你认为这个方向有价值，欢迎基于此代码继续开发，打造一个真正优秀的Windows NTP解决方案。

---

## 构建

```powershell
mkdir build
cd build
cmake ..
cmake --build . --config Release
```

需要 Visual Studio 和 CMake 支持。

---

*"The best time to plant a tree was twenty years ago. The second best time is now."*

或许在未来的某天，Windows上会出现一个真正优秀的NTP客户端。希望这段代码能成为那个项目的起点。