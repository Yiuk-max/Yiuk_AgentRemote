#include "failure.h"
#include "templatematcher.h"

#include <algorithm>

#ifdef YIUK_HAS_OPENCV
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#endif

namespace yiuk::vision {

namespace {

QImage asGray(const QImage &image) {
    if (image.isNull()) return image;
    if (image.format() == QImage::Format_Grayscale8) return image;
    return image.convertToFormat(QImage::Format_Grayscale8);
}

}  // namespace

bool templateMatchingAvailable() {
#ifdef YIUK_HAS_OPENCV
    return true;
#else
    return false;
#endif
}

bool matchTemplateImage(const QImage &haystack, const QImage &needle, const TemplateOptions &options,
                        QVector<TemplateHit> *hits, TemplateStats *stats, QString *code, QString *message) {
    if (hits == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("hits 为空"));
    hits->clear();
    if (stats) *stats = TemplateStats{};
    if (haystack.isNull() || needle.isNull())
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("屏幕或模板图像为空"));
    if (needle.width() <= 0 || needle.height() <= 0)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("模板尺寸无效"));

#ifndef YIUK_HAS_OPENCV
    return failWith(code, message, QStringLiteral("UNSUPPORTED_OPERATION"),
                QStringLiteral("当前客户端未编译 OpenCV，图像模板匹配不可用"));
#else
    const QImage hay = asGray(haystack);
    const QImage tpl = asGray(needle);
    if (hay.isNull() || tpl.isNull())
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("灰度转换失败"));

    QRect region = options.region.isNull()
                       ? QRect(0, 0, hay.width(), hay.height())
                       : options.region.intersected(QRect(0, 0, hay.width(), hay.height()));
    if (region.width() < tpl.width() || region.height() < tpl.height())
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("模板 %1x%2 大于搜索区域 %3x%4")
                        .arg(tpl.width())
                        .arg(tpl.height())
                        .arg(region.width())
                        .arg(region.height()));

    cv::Mat hayMat(region.height(), region.width(), CV_8UC1,
                   const_cast<uchar *>(hay.constBits()) + static_cast<qsizetype>(region.top()) * hay.bytesPerLine() +
                       region.left(),
                   hay.bytesPerLine());
    cv::Mat tplMat(tpl.height(), tpl.width(), CV_8UC1, const_cast<uchar *>(tpl.constBits()), tpl.bytesPerLine());
    cv::Mat hayMatch = hayMat;
    cv::Mat tplMatch = tplMat;
    if (options.edge) {
        cv::Mat hayEdge, tplEdge;
        cv::Canny(hayMat, hayEdge, 80, 160);
        cv::Canny(tplMat, tplEdge, 80, 160);
        hayMatch = hayEdge;
        tplMatch = tplEdge;
    }
    cv::Mat maskMat;
    QImage alpha;
    if (needle.hasAlphaChannel()) {
        alpha = needle.convertToFormat(QImage::Format_Alpha8);
        maskMat = cv::Mat(alpha.height(), alpha.width(), CV_8UC1,
                          const_cast<uchar *>(alpha.constBits()), alpha.bytesPerLine());
    }

    // 现场统计：纯色区域与"最高分"都要能说清楚，hint 才不会一律建议降阈值。
    if (stats) {
        cv::Scalar mean;
        cv::Scalar stddev;
        cv::meanStdDev(hayMat, mean, stddev);
        stats->areaStdDev = stddev[0];
        stats->uniformArea = stddev[0] < 2.0;  // 灰度标准差 < 2 基本就是一片纯色
    }

    cv::Mat result;
    if (!maskMat.empty()) {
        cv::matchTemplate(hayMatch, tplMatch, result, cv::TM_CCORR_NORMED, maskMat);
    } else {
        cv::matchTemplate(hayMatch, tplMatch, result, cv::TM_CCOEFF_NORMED);
    }
    if (stats) {
        double minimum = 0;
        double maximum = 0;
        cv::minMaxLoc(result, &minimum, &maximum);
        // TM_CCOEFF_NORMED 的取值是 [-1, 1]；对外的"最高得分"只报非负部分。
        stats->bestScore = maximum > 0 ? maximum : 0.0;
    }

    struct Candidate {
        double score;
        int x;
        int y;
    };
    QVector<Candidate> candidates;
    const double effectiveThreshold = options.edge ? qMin(options.threshold, 0.40) : options.threshold;
    for (int y = 0; y < result.rows; ++y) {
        for (int x = 0; x < result.cols; ++x) {
            const float score = result.at<float>(y, x);
            if (score >= effectiveThreshold) candidates.append(Candidate{score, x, y});
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate &a, const Candidate &b) { return a.score > b.score; });

    if (options.edge) {
        for (auto &candidate : candidates) {
            const QRect coarse(region.left() + candidate.x, region.top() + candidate.y,
                               tpl.width(), tpl.height());
            const QRect search = coarse.adjusted(-32, -32, 32, 32)
                                     .intersected(QRect(0, 0, hay.width(), hay.height()));
            TemplateOptions refine = options;
            refine.edge = false;
            refine.multiScale = false;
            refine.region = search;
            refine.limit = 1;
            QVector<TemplateHit> refined;
            if (matchTemplateImage(haystack, needle, refine, &refined, nullptr, code, message) &&
                !refined.isEmpty()) {
                candidate.x = refined.first().rect.left() - region.left();
                candidate.y = refined.first().rect.top() - region.top();
                candidate.score = refined.first().score;
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate &a, const Candidate &b) { return a.score > b.score; });

    const int limit = std::max(1, options.limit);
    for (const Candidate &candidate : candidates) {
        const QRect rect(region.left() + candidate.x, region.top() + candidate.y, tpl.width(), tpl.height());
        bool overlaps = false;
        for (const TemplateHit &hit : *hits) {
            const QRect inter = rect.intersected(hit.rect);
            if (inter.isEmpty()) continue;
            const double overlap = static_cast<double>(inter.width()) * inter.height() /
                                   std::min(rect.width() * rect.height(), hit.rect.width() * hit.rect.height());
            if (overlap > 0.3) {  // NMS：IoU 0.3（P0 冻结）
                overlaps = true;
                break;
            }
        }
        if (overlaps) continue;
        hits->append(TemplateHit{rect, candidate.score});
        if (hits->size() >= limit) break;
    }
    return true;
#endif
}

bool matchTemplateImageMultiScale(const QImage &haystack, const QImage &needle,
                                  const TemplateOptions &options, QVector<TemplateHit> *hits,
                                  TemplateStats *stats, QString *code, QString *message) {
    if (hits == nullptr) return failWith(code, message, "INVALID_ARGUMENT", "hits 为空");
    hits->clear();
    if (stats) *stats = TemplateStats{};
    if (haystack.isNull() || needle.isNull())
        return failWith(code, message, "INVALID_ARGUMENT", "屏幕或模板图像为空");
    QVector<TemplateHit> candidates;
    TemplateStats scaleStats;
    for (double scale : {0.75, 1.0, 1.25, 1.5}) {
        const int width = qMax(1, qRound(needle.width() * scale));
        const int height = qMax(1, qRound(needle.height() * scale));
        const QImage scaled = needle.size() == QSize(width, height)
                                  ? needle
                                  : needle.scaled(width, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        TemplateOptions single = options;
        single.multiScale = false;
        single.limit = qMax(1, options.limit * 2);
        QVector<TemplateHit> scaleHits;
        if (!matchTemplateImage(haystack, scaled, single, &scaleHits, &scaleStats, code, message))
            return false;
        for (auto hit : scaleHits) {
            hit.scale = scale;
            candidates.append(hit);
        }
        if (stats && scaleStats.bestScore > stats->bestScore)
            stats->bestScore = scaleStats.bestScore;
        if (stats && scaleStats.uniformArea) stats->uniformArea = true;
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const TemplateHit &a, const TemplateHit &b) { return a.score > b.score; });
    const int limit = std::max(1, options.limit);
    for (const TemplateHit &candidate : candidates) {
        bool overlaps = false;
        for (const TemplateHit &hit : *hits) {
            const QRect inter = candidate.rect.intersected(hit.rect);
            if (inter.isEmpty()) continue;
            const double overlap = double(inter.width() * inter.height()) /
                                   std::min(candidate.rect.width() * candidate.rect.height(),
                                            hit.rect.width() * hit.rect.height());
            if (overlap > 0.3) {
                overlaps = true;
                break;
            }
        }
        if (overlaps) continue;
        hits->append(candidate);
        if (hits->size() >= limit) break;
    }
    return true;
}

}  // namespace yiuk::vision
