// GUI entry point for the Cumalica desktop app.
#include <windows.h>
#include "main_window.h"
#include "../net/tcp_client.h"   // WinsockGuard

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nShowCmd) {
    cumalica::WinsockGuard winsock;     // WSAStartup for the whole process
    if (!winsock.ok()) {
        MessageBoxW(nullptr, L"Failed to initialize Winsock.", L"Cumalica by Animala", MB_ICONERROR);
        return 1;
    }

    cumalica::MainWindow window;
    if (!window.create(hInstance, nShowCmd)) {
        MessageBoxW(nullptr, L"Failed to create the main window.", L"Cumalica by Animala", MB_ICONERROR);
        return 1;
    }
    return window.run();
}
