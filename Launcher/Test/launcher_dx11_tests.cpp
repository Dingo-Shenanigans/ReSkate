#include "Engine/Core/Platform/launcher_support.h"

#include <iostream>

using namespace dingosdk;

int main() {
    std::vector<std::wstring> arguments{L"-nosplash", L"-DX12", L"-dX11", L"-dx11"};
    launcher::request_dx11(arguments);
    launcher::request_dx11(arguments);
    if (launcher::parse_launch_options(arguments).game_arguments != std::vector<std::wstring>{L"-nosplash", L"-dx11"}) {
        std::cerr << "The DX11 toggle must pass exactly one -dx11 and preserve unrelated arguments.\n";
        return 1;
    }
    if (launcher::parse_launch_options({L"-dx12"}).game_arguments != std::vector<std::wstring>{L"-dx12"}) {
        std::cerr << "Without the DX11 toggle, the explicit DX12 argument must be preserved.\n";
        return 1;
    }
}
