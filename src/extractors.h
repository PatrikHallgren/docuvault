#pragma once

#include "llmclient.h"
#include "vaultconfig.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

struct ExtractedDocument {
    bool ok = false;
    QString error;
    QString sourceType; // "pdf", "epub", "html", "markdown"
    QString sourceRef;
    QByteArray rawBytes;
    QString contentHash;
    QString markdownBody;
    QString suggestedTitle;
    QString suggestedAuthor;
    QString suggestedDate;
    QString sourceFilename;
    QString canonicalUrl;
    QString coverHintUrl;
    QString coverHintPath;
    QByteArray coverBytes; // Directly extracted cover image (e.g. EPUB cover or PDF page 1)
    int ocrPages = 0;
    int totalPages = 1;
    QStringList extraLinks;
};

QString sha256Hex(const QByteArray &data);
QString canonicalizeUrl(const QString &url);
bool isSupportedExtension(const QString &filePath);

ExtractedDocument extractFile(const QString &filePath, const VaultConfig &cfg, const LLMClient *llm);
ExtractedDocument extractUrl(const QString &url, const VaultConfig &cfg, const LLMClient *llm, bool discoverLinks = false);
ExtractedDocument extractEpub(const QByteArray &rawBytes, const QString &sourceRef, const QString &sourceFilename);
ExtractedDocument extractHtml(const QByteArray &rawBytes, const QString &sourceRef, const QString &sourceFilename,
                              const QString &baseUrl = QString(), bool discoverLinks = false);
ExtractedDocument extractMarkdown(const QByteArray &rawBytes, const QString &sourceRef, const QString &sourceFilename,
                                  const QString &canonicalUrl = QString());

bool createCoverImage(const ExtractedDocument &extracted, const QString &destPath,
                      const QString &title, const QString &author, bool allowBrowserScreenshot = true);
bool generateTypographicCover(const QString &destPath, const QString &title,
                              const QString &author, const QString &badge);
