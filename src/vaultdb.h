#pragma once

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

struct sqlite3;

struct StoredDocument {
    int id = 0;
    QString slug;
    QString title;
    QString author;
    QString summary;
    QStringList tags;
    QString sourceType; // "pdf", "epub", "html", "markdown"
    QString sourceRef;
    QString canonicalUrl;
    QString contentHash;
    QString noteRelpath;
    QString coverRelpath;
    QString sourceRelpath;
    QString date;
    QString ingestedAt;
    int ocrPages = 0;
    int totalPages = 1;
    int wordCount = 0;
};

struct DocChunk {
    QString heading;
    QString content;
};

struct DuplicateCheck {
    enum Status { Unique, ExactDuplicate, NearDuplicate };
    Status status = Unique;
    StoredDocument existing;
    double similarity = 0.0;
    QString reason;
};

struct SearchHit {
    int docId = 0;
    QString slug;
    QString title;
    QString author;
    QStringList tags;
    QString noteRelpath;
    QString coverRelpath;
    QString snippet;
    double score = 0.0;
};

struct VaultStats {
    int documents = 0;
    int chunks = 0;
    int tags = 0;
    int ocrPages = 0;
};

QVector<float> computeLocalEmbedding(const QString &text, int dim = 384);
float cosineSimilarity(const QVector<float> &a, const QVector<float> &b);
QVector<DocChunk> chunkMarkdown(const QString &markdown, int maxChars = 1200, int overlapChars = 150);

class VaultDB {
public:
    explicit VaultDB(const QString &dbPath);
    ~VaultDB();

    VaultDB(const VaultDB &) = delete;
    VaultDB &operator=(const VaultDB &) = delete;

    bool isOpen() const { return m_db != nullptr; }

    DuplicateCheck checkExactDuplicate(const QString &contentHash, const QString &canonicalUrl = QString()) const;
    DuplicateCheck checkNearDuplicate(const QString &title, const QVector<float> &docEmbedding,
                                      double threshold = 0.90, int excludeDocId = -1) const;

    StoredDocument upsertDocument(StoredDocument doc, const QVector<DocChunk> &chunks,
                                  const QVector<float> &docEmbedding,
                                  const QVector<QVector<float>> &chunkEmbeddings);
    bool deleteDocument(int docId);

    QVector<StoredDocument> listDocuments(const QString &tagFilter = QString()) const;
    bool getDocumentBySlug(const QString &slug, StoredDocument *outDoc) const;
    QStringList allTags() const;
    QVector<QPair<StoredDocument, double>> findRelatedDocuments(int docId, int maxRelated = 5,
                                                                double minScore = 0.35) const;
    QVector<SearchHit> hybridSearch(const QString &query, int limit = 12,
                                    const QString &tagFilter = QString()) const;
    QVector<QPair<StoredDocument, QString>> retrieveForQA(const QString &question, int limit = 6) const;
    VaultStats stats() const;

private:
    void initSchema();
    sqlite3 *m_db = nullptr;
};
