#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include "local_rdp_proto.h"
#include "pal_socket.h"
#include "pal_time.h"
#include "event_bus.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        return 1; \
    } \
} while (0)

struct TestTelemetryEvent {
    int fps;
    double rttMs;
};

int main() {
    // 1. Verify packed wire struct sizes
    CHECK(sizeof(LrdpHeader) == 20);
    CHECK(sizeof(LrdpClientHello) == 24);
    CHECK(sizeof(LrdpServerHello) == 28);
    CHECK(sizeof(LrdpVideoFrameMeta) == 32);
    CHECK(sizeof(LrdpResizeRequest) == 16);
    CHECK(sizeof(LrdpMouseMove) == 12);
    CHECK(sizeof(LrdpMouseButtonEvent) == 16);
    CHECK(sizeof(LrdpMouseWheelEvent) == 16);
    CHECK(sizeof(LrdpKeyEvent) == 8);
    CHECK(sizeof(LrdpUnicodeEvent) == 4);
    CHECK(sizeof(LrdpCursorMode) == 4);
    CHECK(sizeof(LrdpAudioMeta) == 16);
    CHECK(sizeof(LrdpPingPong) == 16);
    CHECK(LRDP_CODEC_AV1_10BIT == 4);

    // 2. Verify EventBus subscribe / publish / unsubscribe
    lrdp::utils::EventBus bus;
    int receivedFps = 0;
    int callCount = 0;
    auto sub = bus.subscribe<TestTelemetryEvent>([&](const TestTelemetryEvent& ev) {
        receivedFps = ev.fps;
        ++callCount;
    });
    bus.publish(TestTelemetryEvent{160, 0.31});
    CHECK(receivedFps == 160 && callCount == 1);
    bus.unsubscribe(sub);
    bus.publish(TestTelemetryEvent{60, 1.0});
    CHECK(callCount == 1);

    // 3. Verify PAL TcpListener + TcpSocket loopback
    lrdp::pal::TcpListener listener;
    constexpr uint16_t kTestPort = 43399;
    CHECK(listener.listenOn(kTestPort));

    std::atomic<bool> serverOk{false};
    std::thread srvThread([&]() {
        auto cli = listener.acceptClient();
        if (!cli) return;
        uint8_t buf[8] = {0};
        if (cli->readExact(buf, 8) && memcmp(buf, "LRDPV2OK", 8) == 0) {
            const uint8_t rep[4] = {'P', 'O', 'N', 'G'};
            serverOk.store(cli->writeAll(rep, 4));
        }
    });

    lrdp::pal::TcpSocket client;
    CHECK(client.connectTo("127.0.0.1", kTestPort));
    const uint8_t msg[8] = {'L', 'R', 'D', 'P', 'V', '2', 'O', 'K'};
    CHECK(client.writeAll(msg, 8));
    uint8_t rep[4] = {0};
    CHECK(client.readExact(rep, 4));
    CHECK(memcmp(rep, "PONG", 4) == 0);
    client.close();
    srvThread.join();
    listener.close();
    CHECK(serverOk.load());

    printf("ALL common/ (proto + pal + EventBus) UNIT TESTS PASSED!\n");
    return 0;
}
