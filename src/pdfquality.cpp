#include "pdfquality.h"

#include <QRegularExpression>
#include <algorithm>

QualityReport assessPageTextQuality(const QString &text, bool hasImages, double minScore) {
    static const QRegularExpression cidRe("\\(cid:\\d+\\)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression wordRe("[A-Za-z\\x{00C0}-\\x{00FF}]{2,}");
    static const QRegularExpression vowelRe("[aeiouyAEIOUY\\x{00C0}-\\x{00FF}]");
    static const QRegularExpression repeatRe("(.)\\1{8,}");

    const QString stripped = text.trimmed();
    QualityReport rep;

    if (stripped.isEmpty()) {
        rep.score = 0.0;
        rep.isClean = false;
        rep.reasons << (hasImages ? "scanned_image_no_text" : "empty_text");
        return rep;
    }

    if (stripped.size() < 35) {
        if (hasImages) {
            rep.score = 0.15;
            rep.isClean = false;
            rep.reasons << "very_little_text_on_image_page";
            return rep;
        }
        if (!wordRe.match(stripped).hasMatch()) {
            rep.score = 0.10;
            rep.isClean = false;
            rep.reasons << "short_non_word_text";
            return rep;
        }
    }

    double score = 1.0;
    int nonWsCount = 0;
    int badChars = 0;
    int symbolChars = 0;
    static const QString okPunct = ".,;:!?-'\"()[]/%$@#&*+=<>—–•·_/\\";

    for (const QChar ch : stripped) {
        if (ch.isSpace())
            continue;
        ++nonWsCount;
        const ushort u = ch.unicode();
        if (u == 0xFFFD || (u >= 0xE000 && u <= 0xF8FF) || ch.category() == QChar::Other_Control) {
            ++badChars;
        } else if (!ch.isLetterOrNumber() && !okPunct.contains(ch)) {
            ++symbolChars;
        }
    }
    const int denom = qMax(1, nonWsCount);

    // 1. (cid:NNN) missing font CMap artifacts
    int cidCount = 0;
    int cidChars = 0;
    auto cidIt = cidRe.globalMatch(stripped);
    while (cidIt.hasNext()) {
        const auto m = cidIt.next();
        ++cidCount;
        cidChars += m.capturedLength();
    }
    if (cidCount > 0) {
        const double cidRatio = static_cast<double>(cidChars) / static_cast<double>(denom);
        score -= qMin(0.75, 0.25 + cidRatio * 2.0);
        rep.reasons << QString("cid_font_artifacts(%1)").arg(cidCount);
    }

    // 2. Replacement / Private Use Area / control glyphs
    const double badRatio = static_cast<double>(badChars) / static_cast<double>(denom);
    if (badRatio > 0.01) {
        score -= qMin(0.70, badRatio * 8.0);
        rep.reasons << QString("corrupt_glyphs(%1%)").arg(badRatio * 100.0, 0, 'f', 1);
    }

    const double symRatio = static_cast<double>(symbolChars) / static_cast<double>(denom);
    if (symRatio > 0.12) {
        score -= qMin(0.50, (symRatio - 0.10) * 2.0);
        rep.reasons << QString("high_unusual_symbols(%1%)").arg(symRatio * 100.0, 0, 'f', 1);
    }

    // 3. Repeated garbage runs
    int repeatCount = 0;
    auto repIt = repeatRe.globalMatch(stripped);
    while (repIt.hasNext()) {
        repIt.next();
        ++repeatCount;
    }
    if (repeatCount >= 3) {
        score -= 0.25;
        rep.reasons << QString("repeated_char_noise(%1)").arg(repeatCount);
    }

    // 4. Token & spacing structure
    static const QRegularExpression wsSplit("\\s+");
    const QStringList tokens = stripped.split(wsSplit, Qt::SkipEmptyParts);
    if (tokens.size() >= 8) {
        int totalLen = 0;
        int singleAlpha = 0;
        for (const QString &t : tokens) {
            totalLen += t.size();
            if (t.size() == 1 && t[0].isLetter())
                ++singleAlpha;
        }
        const double avgLen = static_cast<double>(totalLen) / static_cast<double>(tokens.size());
        const double singleRatio = static_cast<double>(singleAlpha) / static_cast<double>(tokens.size());
        if (singleRatio > 0.35 || avgLen < 2.2) {
            score -= 0.45;
            rep.reasons << QString("exploded_spacing(avg_len=%1)").arg(avgLen, 0, 'f', 1);
        } else if (avgLen > 17.0) {
            score -= 0.45;
            rep.reasons << QString("missing_spaces(avg_len=%1)").arg(avgLen, 0, 'f', 1);
        }
    }

    // 5. Plausible alphabetic word ratio
    if (stripped.size() >= 60) {
        int alphaChars = 0;
        auto wIt = wordRe.globalMatch(stripped);
        while (wIt.hasNext()) {
            const QString w = wIt.next().captured(0);
            if (w.size() <= 3 || vowelRe.match(w).hasMatch())
                alphaChars += w.size();
        }
        const double readableRatio = static_cast<double>(alphaChars) / static_cast<double>(denom);
        if (readableRatio < 0.35) {
            score -= 0.45;
            rep.reasons << QString("low_readable_word_ratio(%1%)").arg(readableRatio * 100.0, 0, 'f', 1);
        }
    }

    rep.score = qBound(0.0, score, 1.0);
    rep.isClean = rep.score >= minScore;
    return rep;
}
