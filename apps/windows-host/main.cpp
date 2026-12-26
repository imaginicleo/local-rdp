#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include "lrdp_base_c.h"

namespace {
std::atomic<bool> gRunning{true};
void onSignal(int) { gRunning.store(false); }
}

int main(int argc, char** argv) {
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);

    uint16_t port = LRDP_DEFAULT_PORT;
    uint32_t outputIndex = 0;
    uint32_t fps = 60;
    uint32_t bitrate = 120000000;
    uint32_t codec = LRDP_CODEC_HEVC;
    int audio = 1;
    double durationSec = 0.0;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) port = static_cast<uint16_t>(atoi(argv[++i]));
        else if (a == "--output" && i + 1 < argc) outputIndex = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--fps" && i + 1 < argc) fps = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--bitrate" && i + 1 < argc) bitrate = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--codec" && i + 1 < argc) {
            std::string cv = argv[++i];
            if (cv == "h264") codec = LRDP_CODEC_H264;
            else codec = LRDP_CODEC_HEVC;
        }
        else if (a == "--no-audio") audio = 0;
        else if (a == "--duration" && i + 1 < argc) durationSec = atof(argv[++i]);
    }

    LrdpHostHandle host = lrdp_host_create();
    if (!host) {
        fprintf(stderr, "[WinHostCLI] lrdp_host_create failed\n");
        return 1;
    }

    if (!lrdp_host_start(host, port, outputIndex, fps, bitrate, codec, audio)) {
        fprintf(stderr, "[WinHostCLI] lrdp_host_start failed on :%u\n", port);
        lrdp_host_destroy(host);
        return 2;
    }

    printf("[WinHostCLI] Windows Host running on 0.0.0.0:%u (output=%u, %ufps, %uMbps, codec=%u, audio=%d). Press Ctrl+C to stop.\n",
           port, outputIndex, fps, bitrate / 1000000U, codec, audio);
    fflush(stdout);

    int ticks = 0;
    while (gRunning.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        ++ticks;
        LrdpHostStats st{};
        if (lrdp_host_get_stats(host, &st) && st.hasClient) {
            printf("[WinHostCLI] %ux%u | %.1f fps | %.1f Mbps | enc=%.2f ms | total=%llu\n",
                   st.captureWidth, st.captureHeight, st.measuredFps, st.bitrateMbps,
                   st.encodeMs, static_cast<unsigned long long>(st.totalEncodedFrames));
            fflush(stdout);
        }
        if (durationSec > 0.0 && static_cast<double>(ticks) >= durationSec) {
            break;
        }
    }

    lrdp_host_stop(host);
    lrdp_host_destroy(host);
    printf("[WinHostCLI] Stopped cleanly.\n");
    return 0;
}
