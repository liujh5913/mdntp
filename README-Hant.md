[English](README-en.md) | 繁體中文 | [简体中文](README.md)

# MDNTP - Modern NTP for Windows

**專案已停止開發**

---

## 現狀

這個專案最初的目標是打造一個 **Chrony for Windows** —— 一款基於Windows平台的高精度NTP時間同步用戶端。市面上至今仍缺乏類似Chrony的高品質NTP解決方案，而Windows自帶的時間服務精度有限。

然而，經過一段時間的探索和實現，我發現這個目標比預想中要困難得多。Windows系統在時鐘調整、高精度時間戳獲取等方面存在諸多限制，難以實現真正的微秒級精度同步。

**因此，我決定正式宣布：MDNTP專案停止開發。**

---

## 關於程式碼

專案中包含了一些基礎實現：

- NTP協議通訊模組
- 時鐘調整模組（支援Step/Slew模式）
- 源管理模組
- Windows服務框架
- 配置管理模組

這些程式碼可能對想要開發類似專案的人有參考價值。

---

## 為什麼放棄

主要原因包括：

1. **Windows API限制**：雖然Windows提供了`SetSystemTimeAdjustmentPrecise`等API，但實際精度遠不如Linux系統
2. **網路時間戳精度**：Windows缺乏硬體時間戳支援，軟體時間戳精度有限
3. **複雜性**：實現一個真正可靠的高精度NTP用戶端需要大量的工程工作和測試
4. **時間與精力**：作為個人專案，難以持續投入足夠的資源

---

## 許可證

本專案採用 **MIT License** 開源。

如果你認為這個方向有價值，歡迎基於此程式碼繼續開發，打造一個真正優秀的Windows NTP解決方案。

---

## 建構

```powershell
mkdir build
cd build
cmake ..
cmake --build . --config Release
```

需要 Visual Studio 和 CMake 支援。

---

*"The best time to plant a tree was twenty years ago. The second best time is now."*

或許在未來的某天，Windows上會出現一個真正優秀的NTP用戶端。希望這段程式碼能成為那個專案的起點。