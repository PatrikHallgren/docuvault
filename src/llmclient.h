#pragma once

#include "vaultconfig.h"
#include "vaultdb.h"

#include <QByteArray>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

struct DocumentMetadata {
    QString title;
    QString author;
    QString summary;
    QStringList tags;
    QString date;
};

QString normalizeTag(const QString &raw);

class LLMClient {
public:
    explicit LLMClient(const VaultConfig &cfg);
    virtual ~LLMClient() = default;

    virtual QPair<bool, QString> healthCheck() const;
    virtual QString ocrImage(const QByteArray &imageBytes, int pageNumber) const;
    virtual DocumentMetadata analyzeDocument(const QString &markdownText,
                                             const QStringList &existingTags,
                                             const QString &suggestedTitle,
                                             const QString &suggestedAuthor,
                                             const QString &suggestedDate,
                                             const QString &sourceRef) const;
    virtual QString answerQuestion(const QString &question,
                                   const QVector<QPair<StoredDocument, QString>> &excerpts) const;

private:
    QString chatCompletion(const QByteArray &payloadJson, int timeoutMs, QString *errorOut = nullptr) const;
    VaultConfig m_cfg;
};
