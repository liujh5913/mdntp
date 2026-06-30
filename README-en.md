English | [繁體中文](README-Hant.md) | [简体中文](README.md)

# MDNTP - Modern NTP for Windows

**Project Discontinued**

---

## Status

This project originally aimed to create a **Chrony for Windows** — a high-precision NTP time synchronization client for the Windows platform. To this day, the market still lacks a high-quality NTP solution similar to Chrony, and the built-in Windows Time Service has limited precision.

However, after a period of exploration and implementation, I found this goal to be much more challenging than expected. The Windows system has numerous limitations in clock adjustment, high-precision timestamp acquisition, and other aspects, making it difficult to achieve true microsecond-level precision synchronization.

**Therefore, I am officially announcing the discontinuation of the MDNTP project.**

---

## About the Code

The project includes several basic implementations:

- NTP protocol communication module
- Clock adjustment module (supports Step/Slew modes)
- Source management module
- Windows service framework
- Configuration management module

This code may be valuable as a reference for anyone looking to develop a similar project.

---

## Why I'm Abandoning This

The main reasons include:

1. **Windows API Limitations**: Although Windows provides APIs like `SetSystemTimeAdjustmentPrecise`, the actual precision is far inferior to Linux systems
2. **Network Timestamp Precision**: Windows lacks hardware timestamp support, limiting software timestamp precision
3. **Complexity**: Implementing a truly reliable high-precision NTP client requires significant engineering effort and testing
4. **Time and Resources**: As a personal project, it's difficult to sustain sufficient investment

---

## License

This project is open-sourced under the **MIT License**.

If you believe this direction has value, feel free to continue development based on this code and create a truly excellent Windows NTP solution.

---

## Build

```powershell
mkdir build
cd build
cmake ..
cmake --build . --config Release
```

Requires Visual Studio and CMake.

---

*"The best time to plant a tree was twenty years ago. The second best time is now."*

Perhaps one day in the future, a truly excellent NTP client will emerge for Windows. I hope this code can serve as the starting point for that project.