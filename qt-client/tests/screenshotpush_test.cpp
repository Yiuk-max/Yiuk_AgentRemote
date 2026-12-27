// 截图推流纯逻辑测试：调度器（指数退避/需求窗口/拥塞）、几何表、缩略图差分。
#include "vision/screenshotpush.h"

#include <QCoreApplication>
#include <QImage>

#include <cstdio>

namespace {
int failures = 0;
void check(bool condition, const QString &what) {
    if (condition) {
        std::printf("ok   %s\n", qPrintable(what));
        return;
    }
    ++failures;
    std::printf("FAIL %s\n", qPrintable(what));
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    using namespace yiuk::vision;

    // 调度器：首次立即到期；无变化时退避翻倍到上限；变化后回到 T_min。
    {
        PushScheduler scheduler;
        check(scheduler.due(0), QStringLiteral("initial capture is due immediately"));
        scheduler.notifyCaptured(0, false);
        check(!scheduler.due(100), QStringLiteral("unchanged backs off from immediate"));
        scheduler.notifyCaptured(400, false);
        check(scheduler.currentIntervalMs() == 800, QStringLiteral("unchanged doubles interval"));
        scheduler.notifyCaptured(1200, false);
        check(scheduler.currentIntervalMs() == 1600, QStringLiteral("interval capped at T_max"));
        scheduler.notifyCaptured(2800, false);
        check(scheduler.currentIntervalMs() == 1600, QStringLiteral("interval stays at T_max"));
        scheduler.notifyCaptured(4400, true);
        check(scheduler.currentIntervalMs() == 200, QStringLiteral("changed resets to T_min"));
        check(!scheduler.due(4500) && scheduler.due(4600), QStringLiteral("next due after T_min"));
    }
    // 需求窗口：立即触发并保持 T_min；窗口外自然退避。
    {
        PushScheduler scheduler;
        scheduler.notifyCaptured(0, false);
        scheduler.notifyCaptured(400, false);
        check(scheduler.currentIntervalMs() == 800, QStringLiteral("pre-demand backoff is 800"));
        scheduler.notifyDemand(1000);
        check(scheduler.due(1000), QStringLiteral("demand triggers immediately"));
        check(scheduler.demandActive(1500) && !scheduler.demandActive(2600), QStringLiteral("demand window bounds"));
        scheduler.notifyCaptured(1000, false);
        check(scheduler.currentIntervalMs() == 200, QStringLiteral("unchanged during demand stays at T_min"));
        check(!scheduler.due(1050), QStringLiteral("demand window does not bypass T_min (no 20 fps)"));
        check(scheduler.due(1200), QStringLiteral("due after T_min in demand window"));
        scheduler.notifyCaptured(1200, false);
        check(scheduler.currentIntervalMs() == 200, QStringLiteral("still in demand"));
        scheduler.notifyCaptured(2800, false);
        check(scheduler.currentIntervalMs() == 400, QStringLiteral("after demand window backoff resumes"));
    }
    // 拥塞：降质量并拉长间隔；变化后质量恢复。
    {
        PushScheduler scheduler;
        check(scheduler.quality() == 70, QStringLiteral("base quality 70"));
        scheduler.notifyCongestion(100);
        check(scheduler.quality() == 60, QStringLiteral("congestion lowers quality step 1"));
        scheduler.notifyCongestion(200);
        check(scheduler.quality() == 50, QStringLiteral("congestion lowers quality step 2"));
        check(scheduler.currentIntervalMs() >= 400, QStringLiteral("congestion widens interval"));
        scheduler.notifyCaptured(1000, true);
        check(scheduler.quality() == 50 && scheduler.currentIntervalMs() >= 400,
              QStringLiteral("changed capture keeps congestion downgrade while congested"));
        scheduler.notifyCaptured(3300, true);
        check(scheduler.quality() == 70, QStringLiteral("changed capture restores quality after congestion window"));
    }
    // 失败退避
    {
        PushScheduler scheduler;
        scheduler.notifyFailure(100);
        check(!scheduler.due(150) && scheduler.due(500), QStringLiteral("failure backs off"));
    }

    // 几何表：保留最近 32 帧、布局变化不命中、会话清理。
    {
        PushFrameGeometryTable table;
        ScreenGeometry geometry;
        geometry.width = 1280; geometry.height = 720;
        geometry.screenWidth = 2560; geometry.screenHeight = 1440;
        geometry.left = -1920;
        for (int i = 0; i < 40; ++i) {
            PushFrameGeometry frame;
            frame.frameId = QStringLiteral("%1").arg(i, 12, 16, QLatin1Char('0'));
            frame.geometry = geometry;
            frame.geometry.left = -1920 + i;
            frame.layoutVersion = QStringLiteral("layout-a");
            frame.takenAtMs = i;
            table.remember(QStringLiteral("s1"), frame);
        }
        check(table.count(QStringLiteral("s1")) == PushFrameGeometryTable::kMaxPerSession,
              QStringLiteral("geometry table keeps last 32 frames"));
        ScreenGeometry found;
        check(table.find(QStringLiteral("s1"), QStringLiteral("000000000027"), QStringLiteral("layout-a"), &found) &&
              found.left == -1920 + 39, QStringLiteral("recent pushed frame resolves geometry"));
        check(!table.find(QStringLiteral("s1"), QStringLiteral("000000000000"), QStringLiteral("layout-a")),
              QStringLiteral("evicted frame is stale"));
        check(!table.find(QStringLiteral("s1"), QStringLiteral("000000000027"), QStringLiteral("layout-b")),
              QStringLiteral("layout change invalidates geometry"));
        check(!table.find(QStringLiteral("s2"), QStringLiteral("000000000027"), QStringLiteral("layout-a")),
              QStringLiteral("other session cannot use geometry"));
        table.forgetSession(QStringLiteral("s1"));
        check(table.count(QStringLiteral("s1")) == 0, QStringLiteral("forgetSession clears geometry"));
    }

    // 缩略图差分：相同/噪声不触发；大块变化触发。
    {
        QImage a(32, 18, QImage::Format_Grayscale8);
        a.fill(80);
        QImage b = a.copy();
        check(pushThumbnailChanged(QImage(), a), QStringLiteral("first thumbnail counts as changed"));
        check(!pushThumbnailChanged(a, b), QStringLiteral("identical thumbnails are unchanged"));
        for (int y = 0; y < 18; ++y) {
            uchar *line = b.scanLine(y);
            for (int x = 0; x < 32; ++x) line[x] = 85; // 小幅噪声
        }
        check(!pushThumbnailChanged(a, b), QStringLiteral("small brightness noise is ignored"));
        for (int y = 0; y < 9; ++y) {
            uchar *line = b.scanLine(y);
            for (int x = 0; x < 16; ++x) line[x] = 220; // 约 1/4 区域明显变化
        }
        check(pushThumbnailChanged(a, b), QStringLiteral("large visual change is detected"));
    }

    if (failures == 0) std::printf("all screenshot push tests passed\n");
    return failures == 0 ? 0 : 1;
}
