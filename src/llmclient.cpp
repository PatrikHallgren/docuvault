#include "llmclient.h"

#include <QBuffer>
#include <QEventLoop>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace {

const QSet<QString> &stopWords() {
    static const QSet<QString> words = {
        "about", "after", "again", "against", "almost", "also", "always", "among",
        "another", "because", "before", "being", "between", "chapter", "could",
        "document", "does", "doing", "during", "each", "every", "first", "found",
        "from", "have", "having", "here", "however", "into", "just", "like", "make",
        "many", "more", "most", "much", "must", "need", "only", "other", "over",
        "page", "part", "section", "should", "since", "some", "such", "than",
        "that", "their", "them", "then", "there", "these", "they", "this", "those",
        "through", "under", "using", "very", "what", "when", "where", "which",
        "while", "will", "with", "within", "without", "would", "your"
    };
    return words;
}

QJsonObject extractJsonObject(QString text) {
    text = text.trimmed();
    if (text.startsWith("```")) {
        QStringList lines = text.split('\n');
        if (!lines.isEmpty() && lines.first().startsWith("```"))
            lines.removeFirst();
        if (!lines.isEmpty() && lines.last().trimmed().startsWith("```"))
            lines.removeLast();
        text = lines.join('\n').trimmed();
    }
    QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    if (doc.isObject())
        return doc.object();

    const int start = text.indexOf('{');
    const int end = text.lastIndexOf('}');
    if (start >= 0 && end > start) {
        doc = QJsonDocument::fromJson(text.mid(start, end - start + 1).toUtf8());
        if (doc.isObject())
            return doc.object();
    }
    return {};
}

DocumentMetadata heuristicMetadata(const QString &markdownText, const QStringList &existingTags,
                                   const QString &suggestedTitle, const QString &suggestedAuthor,
                                   const QString &suggestedDate) {
    DocumentMetadata meta;
    meta.title = suggestedTitle.trimmed().isEmpty() ? "Untitled Document" : suggestedTitle.trimmed();
    meta.author = suggestedAuthor.trimmed().isEmpty() ? "Unknown" : suggestedAuthor.trimmed();
    meta.date = suggestedDate.trimmed();

    static const QRegularExpression paraSplit("\\n\\s*\\n");
    for (const QString &p : markdownText.split(paraSplit, Qt::SkipEmptyParts)) {
        const QString clean = p.simplified();
        if (!clean.isEmpty() && !clean.startsWith('#') && !clean.startsWith("![")
            && !clean.startsWith("---") && !clean.startsWith('|')) {
            meta.summary = clean.size() > 260 ? clean.left(260).trimmed() + "..." : clean;
            break;
        }
    }

    const QString lower = markdownText.toLower();
    for (const QString &tag : existingTags) {
        QString phrase = tag;
        phrase.replace('-', ' ');
        if (lower.contains(phrase) || lower.contains(tag)) {
            if (!meta.tags.contains(tag))
                meta.tags.append(tag);
        }
        if (meta.tags.size() >= 4)
            break;
    }

    static const QRegularExpression wordRe("[a-z]{4,}");
    QHash<QString, int> counts;
    auto it = wordRe.globalMatch(lower);
    while (it.hasNext()) {
        const QString w = it.next().captured(0);
        if (!stopWords().contains(w))
            counts[w] += 1;
    }
    QVector<QPair<QString, int>> ranked;
    for (auto cit = counts.cbegin(); cit != counts.cend(); ++cit)
        ranked.append({cit.key(), cit.value()});
    std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    for (const auto &pair : ranked) {
        const QString norm = normalizeTag(pair.first);
        if (!norm.isEmpty() && !meta.tags.contains(norm))
            meta.tags.append(norm);
        if (meta.tags.size() >= 5)
            break;
    }
    if (meta.tags.isEmpty())
        meta.tags << "untagged";
    return meta;
}

QByteArray resizeToJpeg(const QByteArray &imageBytes, int maxDim) {
    QImage img;
    if (!img.loadFromData(imageBytes))
        return imageBytes;
    if (img.width() > maxDim || img.height() > maxDim)
        img = img.scaled(maxDim, maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "JPEG", 88);
    return out;
}

} // namespace

QString normalizeTag(const QString &raw) {
    static const QRegularExpression cleanRe("[^a-z0-9-]+");
    static const QRegularExpression multiDash("-{2,}");
    QString t = raw.trimmed().toLower();
    while (t.startsWith('#')) t.remove(0, 1);
    t.replace('_', '-');
    t.replace(' ', '-');
    t.replace(cleanRe, "-");
    t.replace(multiDash, "-");
    while (t.startsWith('-')) t.remove(0, 1);
    while (t.endsWith('-')) t.chop(1);
    return t.left(40);
}

LLMClient::LLMClient(const VaultConfig &cfg) : m_cfg(cfg) {}

QPair<bool, QString> LLMClient::healthCheck() const {
    QNetworkAccessManager nam;
    QString base = m_cfg.llmBaseUrl;
    while (base.endsWith('/')) base.chop(1);
    QNetworkRequest req(QUrl(base + "/models"));
    if (!m_cfg.llmApiKey.isEmpty())
        req.setRawHeader("Authorization", ("Bearer " + m_cfg.llmApiKey).toUtf8());

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(3000);
    loop.exec();

    if (!reply->isFinished()) {
        reply->abort();
        reply->deleteLater();
        return {false, "Timeout"};
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (status == 200) {
        const QJsonDocument doc = QJsonDocument::fromJson(body);
        QStringList models;
        for (const QJsonValue &v : doc.object().value("data").toArray()) {
            const QString id = v.toObject().value("id").toString();
            if (!id.isEmpty())
                models.append(id);
        }
        const QString label = models.isEmpty() ? m_cfg.llmModel : models.mid(0, 2).join(", ");
        return {true, label};
    }
    if (status > 0)
        return {false, QString("HTTP %1").arg(status)};
    return {false, errStr};
}

QString LLMClient::chatCompletion(const QByteArray &payloadJson, int timeoutMs, QString *errorOut) const {
    QNetworkAccessManager nam;
    QString base = m_cfg.llmBaseUrl;
    while (base.endsWith('/')) base.chop(1);
    QNetworkRequest req(QUrl(base + "/chat/completions"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    if (!m_cfg.llmApiKey.isEmpty())
        req.setRawHeader("Authorization", ("Bearer " + m_cfg.llmApiKey).toUtf8());

    QNetworkReply *reply = nam.post(req, payloadJson);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();

    if (!reply->isFinished()) {
        reply->abort();
        reply->deleteLater();
        if (errorOut) *errorOut = "Request timed out";
        return {};
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (status != 200) {
        if (errorOut) *errorOut = status > 0 ? QString("HTTP %1").arg(status) : errStr;
        return {};
    }

    const QJsonDocument doc = QJsonDocument::fromJson(body);
    const QJsonArray choices = doc.object().value("choices").toArray();
    if (choices.isEmpty())
        return {};
    return choices.first().toObject().value("message").toObject().value("content").toString().trimmed();
}

QString LLMClient::ocrImage(const QByteArray &imageBytes, int pageNumber) const {
    const QByteArray resized = resizeToJpeg(imageBytes, m_cfg.ocrMaxImageDim);
    const QString dataUri = "data:image/jpeg;base64," + QString::fromLatin1(resized.toBase64());

    QJsonArray userContent;
    userContent.append(QJsonObject{
        {"type", "text"},
        {"text", QString("Transcribe page %1 into clean Markdown.").arg(pageNumber)}
    });
    userContent.append(QJsonObject{
        {"type", "image_url"},
        {"image_url", QJsonObject{{"url", dataUri}}}
    });

    QJsonArray messages;
    messages.append(QJsonObject{
        {"role", "system"},
        {"content", "You are a precise document OCR assistant. Transcribe all readable text from the page image into clean GitHub-flavored Markdown. Preserve headings, lists, code blocks, and tables. Do not add commentary or wrap the entire output in a markdown fence."}
    });
    messages.append(QJsonObject{
        {"role", "user"},
        {"content", userContent}
    });

    QJsonObject payload{
        {"model", m_cfg.effectiveVisionModel()},
        {"messages", messages},
        {"temperature", 0.1},
        {"max_tokens", 2048}
    };
    return chatCompletion(QJsonDocument(payload).toJson(QJsonDocument::Compact), m_cfg.llmTimeoutSeconds * 1000);
}

DocumentMetadata LLMClient::analyzeDocument(const QString &markdownText,
                                            const QStringList &existingTags,
                                            const QString &suggestedTitle,
                                            const QString &suggestedAuthor,
                                            const QString &suggestedDate,
                                            const QString &sourceRef) const {
    const QString excerpt = markdownText.left(m_cfg.llmMaxContextChars);
    const QString existingStr = existingTags.isEmpty() ? "(none yet)" : existingTags.mid(0, 120).join(", ");

    const QString prompt = QString(
        "Analyze the following document and return ONLY a valid JSON object with keys:\n"
        "- \"title\": concise, accurate document title (string)\n"
        "- \"author\": author or organization name, or \"Unknown\" if not stated (string)\n"
        "- \"date\": publication/creation date in YYYY-MM-DD or YYYY format if known, else \"\" (string)\n"
        "- \"summary\": 2-3 sentence summary of what the document is about (string)\n"
        "- \"tags\": array of 3 to 6 concise lowercase kebab-case topic tags\n\n"
        "Tagging rules:\n"
        "- Existing vault tags: [%1]\n"
        "- Strongly prefer reusing matching existing vault tags to avoid synonyms.\n"
        "- Only create a new kebab-case tag when no existing tag fits.\n\n"
        "Hints:\n- Suggested title: %2\n- Suggested author: %3\n- Suggested date: %4\n- Source: %5\n\n"
        "Document content:\n%6")
        .arg(existingStr, suggestedTitle, suggestedAuthor, suggestedDate, sourceRef, excerpt);

    QJsonArray messages;
    messages.append(QJsonObject{{"role", "system"}, {"content", "You are a knowledge-base librarian. Respond strictly with valid JSON."}});
    messages.append(QJsonObject{{"role", "user"}, {"content", prompt}});

    QJsonObject payload{
        {"model", m_cfg.llmModel},
        {"messages", messages},
        {"temperature", 0.2},
        {"max_tokens", 500}
    };

    const QString raw = chatCompletion(QJsonDocument(payload).toJson(QJsonDocument::Compact), m_cfg.llmTimeoutSeconds * 1000);
    if (!raw.isEmpty()) {
        const QJsonObject obj = extractJsonObject(raw);
        if (!obj.isEmpty()) {
            DocumentMetadata meta;
            meta.title = obj.value("title").toString().trimmed();
            if (meta.title.isEmpty()) meta.title = suggestedTitle.isEmpty() ? "Untitled Document" : suggestedTitle;
            meta.author = obj.value("author").toString().trimmed();
            if (meta.author.isEmpty()) meta.author = suggestedAuthor.isEmpty() ? "Unknown" : suggestedAuthor;
            meta.date = obj.value("date").toString().trimmed();
            if (meta.date.isEmpty()) meta.date = suggestedDate;
            meta.summary = obj.value("summary").toString().trimmed();

            for (const QJsonValue &v : obj.value("tags").toArray()) {
                const QString t = normalizeTag(v.toString());
                if (!t.isEmpty() && !meta.tags.contains(t))
                    meta.tags.append(t);
                if (meta.tags.size() >= 6)
                    break;
            }
            if (meta.tags.isEmpty())
                meta.tags << "untagged";
            return meta;
        }
    }

    return heuristicMetadata(markdownText, existingTags, suggestedTitle, suggestedAuthor, suggestedDate);
}

QString LLMClient::answerQuestion(const QString &question,
                                  const QVector<QPair<StoredDocument, QString>> &excerpts) const {
    if (excerpts.isEmpty())
        return "No matching documents were found in the vault for that question.";

    QStringList blocks;
    for (int i = 0; i < excerpts.size(); ++i) {
        const StoredDocument &d = excerpts[i].first;
        blocks << QString("[%1] Title: %2 (Obsidian link: [[%3]])\nAuthor: %4\n%5")
                      .arg(i + 1)
                      .arg(d.title, d.slug, d.author, excerpts[i].second);
    }

    QJsonArray messages;
    messages.append(QJsonObject{
        {"role", "system"},
        {"content", "You answer questions using ONLY the provided vault excerpts. Cite sources using Obsidian wikilinks like [[slug]]. If the excerpts don't contain the answer, say so clearly."}
    });
    messages.append(QJsonObject{
        {"role", "user"},
        {"content", QString("Question: %1\n\nVault excerpts:\n%2").arg(question, blocks.join("\n\n---\n\n"))}
    });

    QJsonObject payload{
        {"model", m_cfg.llmModel},
        {"messages", messages},
        {"temperature", 0.2},
        {"max_tokens", 900}
    };

    QString err;
    const QString answer = chatCompletion(QJsonDocument(payload).toJson(QJsonDocument::Compact),
                                          m_cfg.llmTimeoutSeconds * 1000, &err);
    if (!answer.isEmpty())
        return answer;

    QStringList sources;
    for (const auto &ex : excerpts)
        sources << "[[" + ex.first.slug + "]]";
    return QString("Local LLM server unavailable (%1). Top matching vault documents: %2")
        .arg(err.isEmpty() ? "offline" : err, sources.join(", "));
}
