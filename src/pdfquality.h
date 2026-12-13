#pragma once

#include <QString>
#include <QStringList>

struct QualityReport {
    double score = 1.0;
    bool isClean = true;
    QStringList reasons;
};

QualityReport assessPageTextQuality(const QString &text, bool hasImages = false, double minScore = 0.60);
