#include <avisynth.h>
#include <windows.h>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

const AVS_Linkage* AVS_linkage = nullptr;

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: modass-avisynth-host <script.avs>\n";
        return 2;
    }

    HMODULE avisynth = LoadLibraryW(L"AviSynth.dll");
    if (!avisynth) {
        std::cerr << "AviSynth.dll is not installed for this process architecture\n";
        return 1;
    }

    using CreateEnvironment = IScriptEnvironment*(__stdcall*)(int);
    const auto create_environment = reinterpret_cast<CreateEnvironment>(
        GetProcAddress(avisynth, "CreateScriptEnvironment"));
    if (!create_environment) {
        std::cerr << "CreateScriptEnvironment export was not found\n";
        FreeLibrary(avisynth);
        return 1;
    }

    IScriptEnvironment* environment = create_environment(AVISYNTH_INTERFACE_VERSION);
    if (!environment) {
        std::cerr << "could not create an AviSynth+ script environment\n";
        FreeLibrary(avisynth);
        return 1;
    }

    int exit_code = 0;
    try {
        AVS_linkage = environment->GetAVSLinkage();
        {
            const AVSValue result = environment->Invoke("Import", AVSValue(argv[1]));
            if (!result.IsClip()) throw std::runtime_error("script did not return a video clip");
            const PClip clip = result.AsClip();
            const auto& info = clip->GetVideoInfo();
            if (!info.IsYV12() || info.width != 640 || info.height != 360) {
                throw std::runtime_error("unexpected smoke-test clip format");
            }
            const PVideoFrame frame = clip->GetFrame(0, environment);
            const auto* y_plane = frame->GetReadPtr(PLANAR_Y);
            const int pitch = frame->GetPitch(PLANAR_Y);
            std::size_t changed_luma = 0;
            for (int y = 0; y < info.height; ++y) {
                for (int x = 0; x < info.width; ++x) {
                    if (y_plane[x] != 16) ++changed_luma;
                }
                y_plane += pitch;
            }
            if (changed_luma < 100) {
                throw std::runtime_error("ModASS produced no visible subtitle pixels");
            }
            std::cout << "AviSynth ModASS frame passed: " << info.width << 'x' << info.height
                      << " changed_luma=" << changed_luma << '\n';
        }
    } catch (const AvisynthError& error) {
        std::cerr << "AviSynth error: " << error.msg << '\n';
        exit_code = 1;
    } catch (const std::exception& error) {
        std::cerr << "test failure: " << error.what() << '\n';
        exit_code = 1;
    }

    environment->DeleteScriptEnvironment();
    AVS_linkage = nullptr;
    FreeLibrary(avisynth);
    return exit_code;
}
