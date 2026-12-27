// Import/export marker for the host API. hfbridge.dll (built with HFB_HOST) exports these functions;
// feature modules (DLLs in hfmod\plugins) import them. Host and modules are built with the same
// compiler and the shared C++ runtime (/MD), so std::string / std::function may cross the boundary.
#pragma once
#ifdef HFB_HOST
#define HFB_API __declspec(dllexport)
#else
#define HFB_API __declspec(dllimport)
#endif
