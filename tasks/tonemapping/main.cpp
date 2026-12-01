#include "App.hpp"

#include <cstdlib>
#include <exception>

#include <etna/Etna.hpp>
#include <spdlog/spdlog.h>


int main() {
    spdlog::flush_on(spdlog::level::err);
    int result = EXIT_SUCCESS;
    try {
        App().Run();
    } catch (const std::exception& error) {
        spdlog::error("tonemapping: {}", error.what());
        result = EXIT_FAILURE;
    }

    if (etna::is_initilized()) etna::shutdown();

    return result;
}
