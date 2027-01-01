#include "App.h"
#include "Harness.h"
#include "Log.h"
#include "Paths.h"
#include "simulations/GameOfLife.h"
#include "simulations/Particles.h"
#include "simulations/Scene3DDemo.h"
#include "simulations/SatelliteSim.h"
#include "simulations/SatPhotometry.h"
#include <thread>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
EM_JS(void, web_report_exit, (int code), { if (Module.onExit) Module.onExit(code); });
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

int main(int argc, char **argv)
{
    // Harness flags (docs/HARNESS.md) are parsed before anything else: they decide where the log
    // and settings live. Relative paths in them resolve against the directory the app was launched
    // from, so the launch cwd is recorded before the chdir below.
    {
        std::error_code cwdEc;
        harness::options().launchCwd = std::filesystem::current_path(cwdEc).string();
        std::string err;
        if (!harness::parseArgs(argc, argv, err))
        {
            if (err != "help")
                std::cerr << "Error: " << err << "\n\n";
            std::cerr << harness::usage();
            return err == "help" ? EXIT_SUCCESS : 2;
        }
        if (harness::active())
        {
            const auto &ho = harness::options();
            std::error_code ec;
            std::filesystem::create_directories(ho.outDir, ec);
            if (!ho.useUserData)
            {
                Paths::setUserDataDirOverride(ho.outDir);
                // --settings: start from a given settings.json (e.g. the user's own) instead of the
                // built-in defaults. Copied, so the run can't modify the original.
                if (!ho.settingsPath.empty())
                    std::filesystem::copy_file(ho.settingsPath, std::filesystem::path(ho.outDir) / "settings.json",
                                               std::filesystem::copy_options::overwrite_existing, ec);
            }
        }
    }

    // As early as possible — before any Vulkan call — so an instance/device creation
    // failure (missing driver, unsupported GPU) still lands in the log file (NEW-2).
    Log::init();

    // Read-only game data (assets/, shaders/, constellations.json) lives next to the exe.
    // Most asset loads still use bare relative paths, so anchor the CWD to the exe directory
    // — otherwise launching from Finder or any other directory (CWD = $HOME) fails to find
    // assets/. Shader/JSON loads already resolve against Paths::exeDir() explicitly and are
    // unaffected; userDataDir() also resolves exeDir() explicitly, so writes are unaffected.
    try
    {
        std::error_code ec;
        std::filesystem::current_path(Paths::exeDir(), ec);
        if (ec)
            Log::line("WARN: could not chdir to exe dir: " + ec.message());
    }
    catch (const std::exception &e)
    {
        Log::line(std::string("WARN: chdir to exe dir failed: ") + e.what());
    }

    try
    {
        // ── Pick a simulation ─────────────────────────────────────────────
        // Comment/uncomment to switch. Rebuild to apply.
        // App app(std::make_unique<GameOfLife>());
        // App app(std::make_unique<Particles>());
        // App app(std::make_unique<Scene3DDemo>());
#ifdef __EMSCRIPTEN__
        // Never destroyed: the page ends with its tab, and tearing down with threads still running ends it in an abort,
        // message and all. The page is told the exit code and the runtime stays.
        // The Earthshine tables: 1.5 s of arithmetic on a phone's core, wanted by the satellites' buffers later on.
        std::thread([] { earthshineLut(); }).detach();
        App &app = *new App(std::make_unique<SatelliteSim>());
        int code = EXIT_FAILURE;
        try
        {
            app.run();
            Log::line("the app's loop has ended");
            code = EXIT_SUCCESS;
        }
        catch (const std::exception &e)
        {
            std::cerr << "Fatal: " << e.what() << "\n";
            Log::line(std::string("FATAL: ") + e.what());
        }
        catch (...)
        {
            std::cerr << "Fatal: an error of the browser's (run with trace=1 to see it)\n";
            Log::line("FATAL: an error of the browser's");
        }
        web_report_exit(code);
        emscripten_exit_with_live_runtime();
#else
        App app(std::make_unique<SatelliteSim>());
        app.run();
#endif
    }
    catch (const std::exception &e)
    {
        std::cerr << "Fatal: " << e.what() << "\n";
        Log::line(std::string("FATAL: ") + e.what());

#if defined(_WIN32)
        if (harness::active())
            return EXIT_FAILURE; // never block an unattended run on a modal dialog
        std::string msg = std::string(e.what()) +
                           "\n\nMake sure your GPU drivers are up to date and support Vulkan.\n\n"
                           "Details were written to:\n" + Log::path();
        MessageBoxA(nullptr, msg.c_str(), "Sat Light Sim - Failed to start", MB_OK | MB_ICONERROR);
#endif
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
