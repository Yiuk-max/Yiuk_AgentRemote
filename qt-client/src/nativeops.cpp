#include "nativeops.h"

#include "input/inputcontroller.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QRunnable>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

// 一次待执行的原生操作。定义在文件作用域（不是匿名命名空间），
// 这样 worker 与调度器看到的是同一个类型。
struct PendingOperation {
    NativeOperationDispatcher::Handler handler;
    QJsonObject arguments;
    QString sessionId;
    QString requestId;
    // 与调度器 Job 共享：处理器可以周期性检查它来决定是否提前退出。
    std::shared_ptr<std::atomic_bool> cancelled;
};

namespace {

// 前台切换是异步的：点完立刻取标题，常常还能看到旧窗口。给 400ms 反应时间，
// 一变就立刻返回（正常情况只多花一个 50ms 采样），没变才算“没变”。
QString foregroundAfterClick(const QString &before, const std::atomic_bool *cancelled) {
    QElapsedTimer timer;
    timer.start();
    QString current = yiuk::input::foregroundTitle();
    while (current == before && timer.elapsed() < 400) {
        if (cancelled != nullptr && cancelled->load()) break;
        QThread::msleep(50);
        current = yiuk::input::foregroundTitle();
    }
    return current;
}

// 前台窗口断言（todo 27/38）的结果信封：
//
//   * 断言在投递点（input::click / input::drag 里的 SendInput）之前校验，
//     所以 tripped（不匹配）意味着一个鼠标/键盘事件都没发出；
//   * 成功时给 data 补 foreground_verified=true，以及（要了 expect_foreground_change 时）
//     foreground_after / foreground_changed —— 调用方不可能把"没校验"当成"校验通过"；
//   * 处理器根本没走到投递点（例如没定位到目标）时明确给 verified=false，不冒充校验过。
QJsonObject withForegroundExpectation(const QJsonObject &envelope,
                                      const yiuk::input::ForegroundExpectation &expectation,
                                      const std::atomic_bool *cancelled) {
    if (!expectation.active()) return envelope;
    if (expectation.tripped()) {
        // 保留处理器已经算出来的现场（例如 click_target 的候选列表），只补/改前台字段。
        QJsonObject data = envelope.value(QStringLiteral("data")).toObject();
        data.insert(QStringLiteral("foreground_title"), expectation.actualTitle());
        data.insert(QStringLiteral("expect_window_title"), expectation.expectedTitle());
        data.insert(QStringLiteral("sent"), false);
        return NativeOperationDispatcher::envelopeError(
            QStringLiteral("FOREGROUND_MISMATCH"),
            QStringLiteral("前台窗口\"%1\"与期望\"%2\"不匹配：没有发送任何输入事件")
                .arg(expectation.actualTitle(), expectation.expectedTitle()),
            QStringLiteral("先用 wait_for(window_title=…) 或 click 激活目标窗口后重试；本次没有发送按键/鼠标事件"),
            data);
    }
    if (!envelope.value(QStringLiteral("ok")).toBool()) return envelope;

    QJsonObject data = envelope.value(QStringLiteral("data")).toObject();
    data.insert(QStringLiteral("foreground_verified"), expectation.checked());
    if (expectation.checked() && expectation.expectChange()) {
        const QString after = foregroundAfterClick(expectation.actualTitle(), cancelled);
        data.insert(QStringLiteral("foreground_title"), expectation.actualTitle());
        data.insert(QStringLiteral("foreground_after"), after);
        data.insert(QStringLiteral("foreground_changed"), after != expectation.actualTitle());
    }
    return NativeOperationDispatcher::envelopeOk(data);
}

// OperationTask 把一次操作搬到线程池；结果用 QueuedConnection 送回调度器所在线程（主线程）。
class OperationTask final : public QRunnable {
public:
    OperationTask(NativeOperationDispatcher *dispatcher, std::shared_ptr<PendingOperation> pending)
        : dispatcher_(dispatcher), pending_(std::move(pending)) {
        setAutoDelete(true);
    }

    void run() override {
        // 排队期间已被取消或超时的任务不再执行，避免迟到的点击/按键误伤当前窗口。
        if (pending_->cancelled && pending_->cancelled->load()) return;
        QJsonObject envelope;
        // expect_window_title / expect_foreground_change 只对带这些参数的请求生效：
        // 其它操作连前台标题都不取。登记在当前线程上，由最底层的投递点校验。
        const yiuk::input::ForegroundExpectation expectation(
            pending_->arguments.value(QStringLiteral("expect_window_title")).toString(),
            pending_->arguments.value(QStringLiteral("expect_foreground_change")).toBool(false));
        try {
            envelope = pending_->handler(pending_->sessionId, pending_->arguments, pending_->cancelled.get());
        } catch (const std::exception &error) {
            envelope = NativeOperationDispatcher::envelopeError(
                QStringLiteral("NATIVE_OPERATION_FAILED"), QString::fromUtf8(error.what()));
        } catch (...) {
            envelope = NativeOperationDispatcher::envelopeError(QStringLiteral("NATIVE_OPERATION_FAILED"),
                                                               QStringLiteral("原生操作抛出未知异常"));
        }
        envelope = withForegroundExpectation(envelope, expectation, pending_->cancelled.get());
        // 超时/取消可能已经先结算过：finishFromWorker 会发现 job 不在表里而丢弃这次结果。
        QMetaObject::invokeMethod(
            dispatcher_,
            [dispatcher = dispatcher_, sessionId = pending_->sessionId, requestId = pending_->requestId,
             envelope]() { dispatcher->finishFromWorker(sessionId, requestId, envelope); },
            Qt::QueuedConnection);
    }

private:
    NativeOperationDispatcher *dispatcher_;
    std::shared_ptr<PendingOperation> pending_;
};

}  // namespace

NativeOperationDispatcher::NativeOperationDispatcher(QObject *parent) : QObject(parent) {
    // 只读/观察类原生操作并发执行（最多 4 个，超出自动排队）。
    pool_ = new QThreadPool(this);
    pool_->setMaxThreadCount(4);
    // 键鼠与会改变前台焦点的写操作严格单线程 FIFO 串行，避免互相抢焦点或乱序点击。
    inputPool_ = new QThreadPool(this);
    inputPool_->setMaxThreadCount(1);
}

NativeOperationDispatcher::~NativeOperationDispatcher() {
    cancelAll();
    pool_->clear();
    inputPool_->clear();
    // 视觉/抓屏都是百毫秒级；给有限等待，避免退出时卡在某个 handler 上。
    pool_->waitForDone(3000);
    inputPool_->waitForDone(3000);
}

bool NativeOperationDispatcher::isInputOperation(const QString &operation) {
    return operation.startsWith(QLatin1String("input."))
        || operation == QLatin1String("vision.click_target")
        || operation == QLatin1String("window.act")
        || operation == QLatin1String("window.steps")
        || operation == QLatin1String("window.manage")
        || operation == QLatin1String("window.scroll")
        || operation == QLatin1String("browser.open")
        || operation == QLatin1String("browser.act");
}

void NativeOperationDispatcher::registerOperation(const QString &name, Handler handler) {
    if (name.isEmpty() || !handler) return;
    handlers_.insert(name, std::move(handler));
}

QStringList NativeOperationDispatcher::capabilities() const {
    QStringList names = handlers_.keys();
    names.sort();
    return names;
}

bool NativeOperationDispatcher::supports(const QString &operation) const {
    return handlers_.contains(operation);
}

bool NativeOperationDispatcher::start(const QString &sessionId, const QString &requestId,
                                      const QString &operation, const QJsonObject &arguments,
                                      int timeoutSeconds) {
    if (sessionId.isEmpty() || requestId.isEmpty() || operation.isEmpty()) return false;
    if (knownRequests_.contains(requestId) || jobs_.contains(requestId)) return false;

    const auto handler = handlers_.value(operation);
    if (!handler) {
        // 未知操作也用错误信封回应，而不是静默忽略：让 Agent 看到明确原因。
        QTimer::singleShot(0, this, [this, sessionId, requestId, operation]() {
            emit finished(sessionId, requestId, QStringLiteral("succeeded"),
                          envelopeError(QStringLiteral("UNSUPPORTED_OPERATION"),
                                        QStringLiteral("客户端未注册操作 %1").arg(operation)));
        });
        return true;
    }

    auto job = std::make_shared<Job>();
    job->sessionId = sessionId;
    job->requestId = requestId;
    job->operation = operation;
    jobs_.insert(requestId, job);

    if (timeoutSeconds > 0) {
        auto *timer = new QTimer(this);
        timer->setSingleShot(true);
        job->timer = timer;
        connect(timer, &QTimer::timeout, this, [this, job, timeoutSeconds]() {
            // 超时先于结果：complete() 把 job 从表里摘掉，之后到达的 handler 结果被丢弃。
            job->cancelled->store(true);
            complete(job, QStringLiteral("timed_out"),
                     envelopeError(QStringLiteral("NATIVE_TIMEOUT"),
                                   QStringLiteral("操作在 %1 秒内没有完成").arg(timeoutSeconds)));
        });
        timer->start(timeoutSeconds * 1000);
    }

    auto pending = std::make_shared<PendingOperation>();
    pending->handler = handler;
    pending->arguments = arguments;
    pending->sessionId = sessionId;
    pending->requestId = requestId;
    pending->cancelled = job->cancelled;

    emit activity(sessionId, QStringLiteral("开始原生操作 %1").arg(operation));
    // 线程池里只拿 operation 名与参数；取消标记在 Job 上，complete() 结算后 handler
    // 的返回会被丢弃，因此不需要把 Job 传进 worker（避免生命周期纠缠）。
    // 只读/观察进并发池，键鼠/焦点写操作进串行池（超出容量自动 FIFO 排队，不拒绝）。
    QThreadPool *targetPool = isInputOperation(operation) ? inputPool_ : pool_;
    targetPool->start(new OperationTask(this, pending));
    return true;
}

void NativeOperationDispatcher::cancel(const QString &requestId) {
    const auto job = jobs_.value(requestId);
    if (!job) return;
    // 让处理器看到标记，但**先不结算**：拖动的按键、抓屏的 GDI 句柄都还没收尾，
    // 这时候报“已取消”等于在说一句自己都不确定的话。处理器返回后再按它的结果收敛，
    // 最多等 kCancelGraceMs。
    job->cancelled->store(true);
    if (job->cancelRequested) return;
    job->cancelRequested = true;
    auto *grace = new QTimer(this);
    grace->setSingleShot(true);
    job->cancelTimer = grace;
    connect(grace, &QTimer::timeout, this, [this, job]() {
        complete(job, QStringLiteral("cancelled"),
                 envelopeError(QStringLiteral("CANCELLED"),
                               QStringLiteral("操作已被取消（等待设备收尾超时）")));
    });
    grace->start(kCancelGraceMs);
}

void NativeOperationDispatcher::cancelSession(const QString &sessionId) {
    const auto requestIds = jobs_.keys();
    for (const QString &requestId : requestIds) {
        const auto job = jobs_.value(requestId);
        if (job && job->sessionId == sessionId) cancel(requestId);
    }
}

void NativeOperationDispatcher::cancelAll() {
    const auto requestIds = jobs_.keys();
    for (const QString &requestId : requestIds) cancel(requestId);
}

int NativeOperationDispatcher::activeCount() const { return jobs_.size(); }

void NativeOperationDispatcher::finishFromWorker(const QString &sessionId, const QString &requestId,
                                                const QJsonObject &envelope) {
    const auto job = jobs_.value(requestId);
    if (!job || job->sessionId != sessionId) return;  // 已被超时/取消结算
    if (job->cancelRequested && !envelope.value(QStringLiteral("ok")).toBool()) {
        // 处理器是在看到取消标记后停下的：清理已经做完了，现在才可以说 cancelled。
        complete(job, QStringLiteral("cancelled"), envelope);
        return;
    }
    // 取消来得太晚，处理器已经把活干完了：照实报 succeeded，不伪报取消。
    complete(job, QStringLiteral("succeeded"), envelope);
}

void NativeOperationDispatcher::complete(const JobPtr &job, const QString &status, const QJsonObject &envelope) {
    if (!job) return;
    // 同一个 request 只结算一次：先到者赢。
    if (jobs_.value(job->requestId) != job) return;
    jobs_.remove(job->requestId);
    // 只在最近一段时间内挡重复请求；表满就整体清空，避免长期运行无限增长。
    if (knownRequests_.size() > 512) knownRequests_.clear();
    knownRequests_.insert(job->requestId);
    if (job->timer) {
        job->timer->stop();
        job->timer->deleteLater();
        job->timer = nullptr;
    }
    if (job->cancelTimer) {
        job->cancelTimer->stop();
        job->cancelTimer->deleteLater();
        job->cancelTimer = nullptr;
    }
    job->cancelled->store(true);

    QJsonObject payload = envelope;
    // 信封超限就换成错误：宁可让 Agent 看到明确失败，也不要发一个必然被截断的帧。
    const int size = QJsonDocument(payload).toJson(QJsonDocument::Compact).size();
    if (size > kMaxEnvelopeBytes) {
        payload = envelopeError(QStringLiteral("NATIVE_RESULT_TOO_LARGE"),
                                QStringLiteral("结果 %1 字节，超过客户端上限 %2 字节").arg(size).arg(kMaxEnvelopeBytes),
                                QStringLiteral("缩小 region 或减少 limit 后重试"));
    }
    emit activity(job->sessionId, QStringLiteral("原生操作 %1：%2").arg(job->operation, status));
    emit finished(job->sessionId, job->requestId, status, payload);
}

QJsonObject NativeOperationDispatcher::envelopeOk(const QJsonObject &data) {
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("data"), data}};
}

QJsonObject NativeOperationDispatcher::envelopeError(const QString &code, const QString &message,
                                                     const QString &hint, const QJsonObject &data) {
    QJsonObject envelope{
        {QStringLiteral("ok"), false},
        {QStringLiteral("code"), code},
        {QStringLiteral("message"), message},
    };
    if (!hint.isEmpty()) envelope.insert(QStringLiteral("hint"), hint);
    if (!data.isEmpty()) envelope.insert(QStringLiteral("data"), data);
    return envelope;
}
