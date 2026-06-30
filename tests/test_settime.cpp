#include <windows.h>
#include <iostream>
#include <iomanip>

void PrintSystemTime() {
    SYSTEMTIME st;
    GetSystemTime(&st);
    std::cout << "Current UTC time: " 
              << st.wYear << "-" << std::setw(2) << std::setfill('0') << st.wMonth << "-" << std::setw(2) << st.wDay 
              << " " << std::setw(2) << st.wHour << ":" << std::setw(2) << st.wMinute << ":" << std::setw(2) << st.wSecond
              << "." << std::setw(3) << st.wMilliseconds << std::endl;
}

int main() {
    std::cout << "=== SetSystemTime Test ===" << std::endl;
    
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        std::cerr << "OpenProcessToken failed, error=" << GetLastError() << std::endl;
        return 1;
    }

    LUID luid;
    if (!LookupPrivilegeValueW(nullptr, L"SeSystemtimePrivilege", &luid)) {
        std::cerr << "LookupPrivilegeValue failed, error=" << GetLastError() << std::endl;
        CloseHandle(hToken);
        return 1;
    }

    TOKEN_PRIVILEGES tp;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    if (!AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr)) {
        std::cerr << "AdjustTokenPrivileges failed, error=" << GetLastError() << std::endl;
        CloseHandle(hToken);
        return 1;
    }
    CloseHandle(hToken);

    std::cout << "Privilege enabled" << std::endl;

    PrintSystemTime();

    SYSTEMTIME st;
    GetSystemTime(&st);
    st.wSecond += 5;
    if (st.wSecond >= 60) {
        st.wSecond -= 60;
        st.wMinute++;
    }

    std::cout << "Setting time +5 seconds..." << std::endl;
    std::cout << "Target time: " 
              << st.wYear << "-" << std::setw(2) << std::setfill('0') << st.wMonth << "-" << std::setw(2) << st.wDay 
              << " " << std::setw(2) << st.wHour << ":" << std::setw(2) << st.wMinute << ":" << std::setw(2) << st.wSecond << std::endl;

    if (!SetSystemTime(&st)) {
        std::cerr << "SetSystemTime FAILED, error=" << GetLastError() << std::endl;
        return 1;
    }

    std::cout << "SetSystemTime succeeded" << std::endl;

    Sleep(100);
    PrintSystemTime();

    return 0;
}
