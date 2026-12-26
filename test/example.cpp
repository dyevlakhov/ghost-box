// Stands in for a faulty plugin: example.asi
#include <windows.h>
extern "C" __declspec(dllexport) void burn(int ms) { DWORD t = GetTickCount(); volatile int x = 0; while (GetTickCount() - t < (DWORD)ms) x = x + 1; }
extern "C" __declspec(dllexport) void nap(int ms) { Sleep(ms); }
extern "C" __declspec(dllexport) void crash(int) { *(volatile int *)0x44 = 1; }
extern "C" __declspec(dllexport) void deep(int n) { volatile char b[4096]; b[n & 4095] = 1; deep(n + 1); b[0] = b[1]; }
