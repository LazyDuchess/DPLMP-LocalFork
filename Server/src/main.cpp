#include "Server.h"
#include <iostream>
int main(int argc, char **argv) {
    if (enet_initialize() != 0)
        return 1;
    try {
        std::filesystem::path config = argc > 1 ? argv[1] : "server.ini";
        if (argc == 1 && !std::filesystem::exists(config))
            config = std::filesystem::absolute(argv[0]).parent_path() / config;
        mp::Server server(config);
        server.run();
    } catch (const std::exception &ex) {
        std::cerr << ex.what() << '\n';
        enet_deinitialize();
        return 1;
    }
    enet_deinitialize();
}
