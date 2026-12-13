#include "vaultdb.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <sqlite3.h>

namespace {

QString normalizeTitle(const QString &title) {
    static const QRegularExpression re("[^a-z0-9]+");
    return title.toLower().replace(re, " ").trimmed();
}

QString sanitizeFtsQuery(const QString &query) {
    static const QRegularExpression wordRe("[A-Za-z0-9_]+");
    QStringList quoted;
    auto it = wordRe.globalMatch(query);
    while (it.hasNext()) {
        quoted.append("\"" + it.next().captured(0) + "\"");
    }
    return quoted.join(" OR ");
}

QString makeSnippet(const QString &text, const QString &query, int maxLen = 240) {
    static const QRegularExpression wsRe("\\s+");
    const QString compact = text.simplified();
    if (compact.size() <= maxLen)
        return compact;

    static const QRegularExpression wordRe("[A-Za-z0-9_]{2,}");
    const QString lower = compact.toLower();
    int pos = -1;
    auto it = wordRe.globalMatch(query);
    while (it.hasNext()) {
        const QString tok = it.next().captured(0).toLower();
        const int idx = lower.indexOf(tok);
        if (idx >= 0) {
            pos = idx;
            break;
        }
    }
    if (pos < 0)
        return compact.left(maxLen).trimmed() + "...";
    const int start = qMax(0, pos - maxLen / 3);
    const int end = qMin(compact.size(), start + maxLen);
    return QString(start > 0 ? "..." : "") + compact.mid(start, end - start).trimmed()
           + QString(end < compact.size() ? "..." : "");
}

QByteArray vecToBlob(const QVector<float> &vec) {
    if (vec.isEmpty())
        return {};
    QByteArray blob(vec.size() * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    std::memcpy(blob.data(), vec.constData(), static_cast<size_t>(blob.size()));
    return blob;
}

QVector<float> blobToVec(const void *data, int bytes) {
    if (!data || bytes <= 0 || (bytes % static_cast<int>(sizeof(float))) != 0)
        return {};
    const int count = bytes / static_cast<int>(sizeof(float));
    QVector<float> vec(count);
    std::memcpy(vec.data(), data, static_cast<size_t>(bytes));
    return vec;
}

QString colText(sqlite3_stmt *stmt, int col) {
    const unsigned char *txt = sqlite3_column_text(stmt, col);
    return txt ? QString::fromUtf8(reinterpret_cast<const char *>(txt)) : QString();
}

QStringList jsonToTags(const QString &json) {
    QStringList out;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (doc.isArray()) {
        for (const QJsonValue &v : doc.array())
            out.append(v.toString());
    }
    return out;
}

QString tagsToJson(const QStringList &tags) {
    QJsonArray arr;
    for (const QString &t : tags)
        arr.append(t);
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

StoredDocument rowToDoc(sqlite3_stmt *stmt) {
    StoredDocument d;
    d.id = sqlite3_column_int(stmt, 0);
    d.slug = colText(stmt, 1);
    d.title = colText(stmt, 2);
    d.author = colText(stmt, 3);
    d.summary = colText(stmt, 4);
    d.tags = jsonToTags(colText(stmt, 5));
    d.sourceType = colText(stmt, 6);
    d.sourceRef = colText(stmt, 7);
    d.canonicalUrl = colText(stmt, 8);
    d.contentHash = colText(stmt, 9);
    d.noteRelpath = colText(stmt, 10);
    d.coverRelpath = colText(stmt, 11);
    d.sourceRelpath = colText(stmt, 12);
    d.date = colText(stmt, 13);
    d.ingestedAt = colText(stmt, 14);
    d.ocrPages = sqlite3_column_int(stmt, 15);
    d.totalPages = sqlite3_column_int(stmt, 16);
    d.wordCount = sqlite3_column_int(stmt, 17);
    return d;
}

} // namespace

QVector<float> computeLocalEmbedding(const QString &text, int dim) {
    QVector<float> vec(dim, 0.0f);
    static const QRegularExpression tokRe("[a-z0-9]{2,}");
    const QString lower = text.toLower();
    QStringList features;
    auto it = tokRe.globalMatch(lower);
    while (it.hasNext()) {
        const QString tok = it.next().captured(0);
        features.append(tok);
        if (tok.size() >= 4) {
            for (int i = 0; i <= tok.size() - 3; ++i)
                features.append("3g:" + tok.mid(i, 3));
        }
    }

    for (const QString &feat : features) {
        const QByteArray digest = QCryptographicHash::hash(feat.toUtf8(), QCryptographicHash::Sha256);
        quint64 val = 0;
        std::memcpy(&val, digest.constData(), sizeof(val));
        const int idx = static_cast<int>(val % static_cast<quint64>(dim));
        const float sign = ((val >> 32) & 1ULL) == 0 ? 1.0f : -1.0f;
        vec[idx] += sign;
    }

    double normSq = 0.0;
    for (float v : vec)
        normSq += static_cast<double>(v) * static_cast<double>(v);
    if (normSq > 0.0) {
        const float inv = static_cast<float>(1.0 / std::sqrt(normSq));
        for (float &v : vec)
            v *= inv;
    }
    return vec;
}

float cosineSimilarity(const QVector<float> &a, const QVector<float> &b) {
    if (a.isEmpty() || a.size() != b.size())
        return 0.0f;
    double dot = 0.0;
    for (int i = 0; i < a.size(); ++i)
        dot += static_cast<double>(a[i]) * static_cast<double>(b[i]);
    return static_cast<float>(dot);
}

QVector<DocChunk> chunkMarkdown(const QString &markdown, int maxChars, int overlapChars) {
    const QStringList lines = markdown.split('\n');
    QVector<QPair<QString, QStringList>> sections;
    QString currentHeading = "Introduction";
    QStringList currentLines;

    for (const QString &line : lines) {
        if (line.startsWith('#')) {
            if (!currentLines.isEmpty()) {
                sections.append({currentHeading, currentLines});
                currentLines.clear();
            }
            QString h = line;
            while (h.startsWith('#'))
                h.remove(0, 1);
            currentHeading = h.trimmed().isEmpty() ? "Section" : h.trimmed();
        } else {
            currentLines.append(line);
        }
    }
    if (!currentLines.isEmpty())
        sections.append({currentHeading, currentLines});

    QVector<DocChunk> chunks;
    for (const auto &sec : sections) {
        const QString body = sec.second.join('\n').trimmed();
        if (body.isEmpty())
            continue;
        if (body.size() <= maxChars) {
            chunks.append({sec.first, body});
            continue;
        }
        int start = 0;
        while (start < body.size()) {
            int end = qMin(body.size(), start + maxChars);
            if (end < body.size()) {
                const int nl = body.lastIndexOf("\n\n", end);
                if (nl > start + maxChars / 2) {
                    end = nl;
                } else {
                    const int sp = body.lastIndexOf(' ', end);
                    if (sp > start + maxChars / 2)
                        end = sp;
                }
            }
            const QString piece = body.mid(start, end - start).trimmed();
            if (!piece.isEmpty())
                chunks.append({sec.first, piece});
            if (end >= body.size())
                break;
            start = qMax(end - overlapChars, start + 1);
        }
    }
    if (chunks.isEmpty())
        chunks.append({"Document", markdown.trimmed().left(maxChars)});
    return chunks;
}

VaultDB::VaultDB(const QString &dbPath) {
    QDir().mkpath(QFileInfo(dbPath).absolutePath());
    if (sqlite3_open(dbPath.toUtf8().constData(), &m_db) == SQLITE_OK) {
        sqlite3_busy_timeout(m_db, 5000);
        initSchema();
    } else {
        if (m_db) {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
    }
}

VaultDB::~VaultDB() {
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

void VaultDB::initSchema() {
    static const char *sql = R"SQL(
        PRAGMA foreign_keys = ON;
        PRAGMA journal_mode = WAL;

        CREATE TABLE IF NOT EXISTS documents (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            slug TEXT NOT NULL UNIQUE,
            title TEXT NOT NULL,
            author TEXT NOT NULL DEFAULT '',
            summary TEXT NOT NULL DEFAULT '',
            tags_json TEXT NOT NULL DEFAULT '[]',
            source_type TEXT NOT NULL,
            source_ref TEXT NOT NULL,
            canonical_url TEXT NOT NULL DEFAULT '',
            content_hash TEXT NOT NULL,
            note_relpath TEXT NOT NULL,
            cover_relpath TEXT NOT NULL DEFAULT '',
            source_relpath TEXT NOT NULL DEFAULT '',
            date TEXT NOT NULL DEFAULT '',
            ingested_at TEXT NOT NULL,
            ocr_pages INTEGER NOT NULL DEFAULT 0,
            total_pages INTEGER NOT NULL DEFAULT 1,
            word_count INTEGER NOT NULL DEFAULT 0,
            doc_embedding BLOB
        );

        CREATE INDEX IF NOT EXISTS idx_documents_hash ON documents(content_hash);
        CREATE INDEX IF NOT EXISTS idx_documents_url ON documents(canonical_url);

        CREATE TABLE IF NOT EXISTS chunks (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            doc_id INTEGER NOT NULL REFERENCES documents(id) ON DELETE CASCADE,
            chunk_index INTEGER NOT NULL,
            heading TEXT NOT NULL DEFAULT '',
            content TEXT NOT NULL,
            embedding BLOB
        );

        CREATE INDEX IF NOT EXISTS idx_chunks_doc_id ON chunks(doc_id);

        CREATE VIRTUAL TABLE IF NOT EXISTS chunks_fts USING fts5(
            title,
            author,
            tags,
            heading,
            content,
            doc_id UNINDEXED,
            chunk_id UNINDEXED,
            tokenize='porter unicode61'
        );
    )SQL";
    sqlite3_exec(m_db, sql, nullptr, nullptr, nullptr);
}

DuplicateCheck VaultDB::checkExactDuplicate(const QString &contentHash, const QString &canonicalUrl) const {
    DuplicateCheck res;
    if (!m_db)
        return res;

    if (!contentHash.isEmpty()) {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count FROM documents WHERE content_hash = ? LIMIT 1", -1, &stmt, nullptr) == SQLITE_OK) {
            const QByteArray h = contentHash.toUtf8();
            sqlite3_bind_text(stmt, 1, h.constData(), h.size(), SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                res.status = DuplicateCheck::ExactDuplicate;
                res.existing = rowToDoc(stmt);
                res.similarity = 1.0;
                res.reason = "Exact content hash match";
                sqlite3_finalize(stmt);
                return res;
            }
            sqlite3_finalize(stmt);
        }
    }

    if (!canonicalUrl.isEmpty()) {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count FROM documents WHERE canonical_url = ? AND canonical_url != '' LIMIT 1", -1, &stmt, nullptr) == SQLITE_OK) {
            const QByteArray u = canonicalUrl.toUtf8();
            sqlite3_bind_text(stmt, 1, u.constData(), u.size(), SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                res.status = DuplicateCheck::ExactDuplicate;
                res.existing = rowToDoc(stmt);
                res.similarity = 1.0;
                res.reason = "Canonical URL already ingested";
                sqlite3_finalize(stmt);
                return res;
            }
            sqlite3_finalize(stmt);
        }
    }

    return res;
}

DuplicateCheck VaultDB::checkNearDuplicate(const QString &title, const QVector<float> &docEmbedding,
                                           double threshold, int excludeDocId) const {
    DuplicateCheck res;
    if (!m_db)
        return res;

    const QString normTitle = normalizeTitle(title);
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count,doc_embedding FROM documents", -1, &stmt, nullptr) != SQLITE_OK)
        return res;

    double bestSim = 0.0;
    StoredDocument bestDoc;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const StoredDocument doc = rowToDoc(stmt);
        if (excludeDocId >= 0 && doc.id == excludeDocId)
            continue;
        const QVector<float> vec = blobToVec(sqlite3_column_blob(stmt, 18), sqlite3_column_bytes(stmt, 18));
        const double sim = static_cast<double>(cosineSimilarity(vec, docEmbedding));
        if (!normTitle.isEmpty() && normTitle == normalizeTitle(doc.title) && (sim >= 0.65 || vec.isEmpty())) {
            res.status = DuplicateCheck::NearDuplicate;
            res.existing = doc;
            res.similarity = qMax(sim, 0.95);
            res.reason = "Matching document title";
            sqlite3_finalize(stmt);
            return res;
        }
        if (sim > bestSim) {
            bestSim = sim;
            bestDoc = doc;
        }
    }
    sqlite3_finalize(stmt);

    if (bestDoc.id > 0 && bestSim >= threshold) {
        res.status = DuplicateCheck::NearDuplicate;
        res.existing = bestDoc;
        res.similarity = bestSim;
        res.reason = QString("High similarity (%1%)").arg(qRound(bestSim * 100.0));
    }
    return res;
}

StoredDocument VaultDB::upsertDocument(StoredDocument doc, const QVector<DocChunk> &chunks,
                                       const QVector<float> &docEmbedding,
                                       const QVector<QVector<float>> &chunkEmbeddings) {
    if (!m_db)
        return doc;

    sqlite3_exec(m_db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);

    int existingId = -1;
    {
        sqlite3_stmt *q = nullptr;
        if (sqlite3_prepare_v2(m_db, "SELECT id FROM documents WHERE slug = ?", -1, &q, nullptr) == SQLITE_OK) {
            const QByteArray s = doc.slug.toUtf8();
            sqlite3_bind_text(q, 1, s.constData(), s.size(), SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW)
                existingId = sqlite3_column_int(q, 0);
            sqlite3_finalize(q);
        }
    }

    const QString tagsJson = tagsToJson(doc.tags);
    const QString tagsText = doc.tags.join(' ');
    const QByteArray docBlob = vecToBlob(docEmbedding);

    auto bindText = [](sqlite3_stmt *s, int idx, const QString &val) {
        const QByteArray utf = val.toUtf8();
        sqlite3_bind_text(s, idx, utf.constData(), utf.size(), SQLITE_TRANSIENT);
    };

    int docId = existingId;
    if (existingId > 0) {
        sqlite3_stmt *u = nullptr;
        const char *sql = "UPDATE documents SET title=?,author=?,summary=?,tags_json=?,source_type=?,source_ref=?,canonical_url=?,content_hash=?,note_relpath=?,cover_relpath=?,source_relpath=?,date=?,ingested_at=?,ocr_pages=?,total_pages=?,word_count=?,doc_embedding=? WHERE id=?";
        if (sqlite3_prepare_v2(m_db, sql, -1, &u, nullptr) == SQLITE_OK) {
            bindText(u, 1, doc.title);
            bindText(u, 2, doc.author);
            bindText(u, 3, doc.summary);
            bindText(u, 4, tagsJson);
            bindText(u, 5, doc.sourceType);
            bindText(u, 6, doc.sourceRef);
            bindText(u, 7, doc.canonicalUrl);
            bindText(u, 8, doc.contentHash);
            bindText(u, 9, doc.noteRelpath);
            bindText(u, 10, doc.coverRelpath);
            bindText(u, 11, doc.sourceRelpath);
            bindText(u, 12, doc.date);
            bindText(u, 13, doc.ingestedAt);
            sqlite3_bind_int(u, 14, doc.ocrPages);
            sqlite3_bind_int(u, 15, doc.totalPages);
            sqlite3_bind_int(u, 16, doc.wordCount);
            sqlite3_bind_blob(u, 17, docBlob.constData(), docBlob.size(), SQLITE_TRANSIENT);
            sqlite3_bind_int(u, 18, existingId);
            sqlite3_step(u);
            sqlite3_finalize(u);
        }
        sqlite3_stmt *d1 = nullptr;
        if (sqlite3_prepare_v2(m_db, "DELETE FROM chunks WHERE doc_id=?", -1, &d1, nullptr) == SQLITE_OK) {
            sqlite3_bind_int(d1, 1, existingId);
            sqlite3_step(d1);
            sqlite3_finalize(d1);
        }
        sqlite3_stmt *d2 = nullptr;
        if (sqlite3_prepare_v2(m_db, "DELETE FROM chunks_fts WHERE doc_id=?", -1, &d2, nullptr) == SQLITE_OK) {
            sqlite3_bind_int(d2, 1, existingId);
            sqlite3_step(d2);
            sqlite3_finalize(d2);
        }
    } else {
        sqlite3_stmt *ins = nullptr;
        const char *sql = "INSERT INTO documents (slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count,doc_embedding) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
        if (sqlite3_prepare_v2(m_db, sql, -1, &ins, nullptr) == SQLITE_OK) {
            bindText(ins, 1, doc.slug);
            bindText(ins, 2, doc.title);
            bindText(ins, 3, doc.author);
            bindText(ins, 4, doc.summary);
            bindText(ins, 5, tagsJson);
            bindText(ins, 6, doc.sourceType);
            bindText(ins, 7, doc.sourceRef);
            bindText(ins, 8, doc.canonicalUrl);
            bindText(ins, 9, doc.contentHash);
            bindText(ins, 10, doc.noteRelpath);
            bindText(ins, 11, doc.coverRelpath);
            bindText(ins, 12, doc.sourceRelpath);
            bindText(ins, 13, doc.date);
            bindText(ins, 14, doc.ingestedAt);
            sqlite3_bind_int(ins, 15, doc.ocrPages);
            sqlite3_bind_int(ins, 16, doc.totalPages);
            sqlite3_bind_int(ins, 17, doc.wordCount);
            sqlite3_bind_blob(ins, 18, docBlob.constData(), docBlob.size(), SQLITE_TRANSIENT);
            sqlite3_step(ins);
            sqlite3_finalize(ins);
            docId = static_cast<int>(sqlite3_last_insert_rowid(m_db));
        }
    }

    for (int i = 0; i < chunks.size(); ++i) {
        const QByteArray cBlob = i < chunkEmbeddings.size() ? vecToBlob(chunkEmbeddings[i]) : QByteArray();
        sqlite3_stmt *ci = nullptr;
        int chunkId = 0;
        if (sqlite3_prepare_v2(m_db, "INSERT INTO chunks (doc_id,chunk_index,heading,content,embedding) VALUES (?,?,?,?,?)", -1, &ci, nullptr) == SQLITE_OK) {
            sqlite3_bind_int(ci, 1, docId);
            sqlite3_bind_int(ci, 2, i);
            bindText(ci, 3, chunks[i].heading);
            bindText(ci, 4, chunks[i].content);
            sqlite3_bind_blob(ci, 5, cBlob.constData(), cBlob.size(), SQLITE_TRANSIENT);
            sqlite3_step(ci);
            sqlite3_finalize(ci);
            chunkId = static_cast<int>(sqlite3_last_insert_rowid(m_db));
        }
        sqlite3_stmt *fi = nullptr;
        if (sqlite3_prepare_v2(m_db, "INSERT INTO chunks_fts (title,author,tags,heading,content,doc_id,chunk_id) VALUES (?,?,?,?,?,?,?)", -1, &fi, nullptr) == SQLITE_OK) {
            bindText(fi, 1, doc.title);
            bindText(fi, 2, doc.author);
            bindText(fi, 3, tagsText);
            bindText(fi, 4, chunks[i].heading);
            bindText(fi, 5, chunks[i].content);
            sqlite3_bind_int(fi, 6, docId);
            sqlite3_bind_int(fi, 7, chunkId);
            sqlite3_step(fi);
            sqlite3_finalize(fi);
        }
    }

    sqlite3_exec(m_db, "COMMIT;", nullptr, nullptr, nullptr);
    doc.id = docId;
    return doc;
}

bool VaultDB::deleteDocument(int docId) {
    if (!m_db)
        return false;
    sqlite3_exec(m_db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
    sqlite3_stmt *s1 = nullptr;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM chunks_fts WHERE doc_id=?", -1, &s1, nullptr) == SQLITE_OK) {
        sqlite3_bind_int(s1, 1, docId);
        sqlite3_step(s1);
        sqlite3_finalize(s1);
    }
    sqlite3_stmt *s2 = nullptr;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM documents WHERE id=?", -1, &s2, nullptr) == SQLITE_OK) {
        sqlite3_bind_int(s2, 1, docId);
        sqlite3_step(s2);
        sqlite3_finalize(s2);
    }
    sqlite3_exec(m_db, "COMMIT;", nullptr, nullptr, nullptr);
    return true;
}

QVector<StoredDocument> VaultDB::listDocuments(const QString &tagFilter) const {
    QVector<StoredDocument> out;
    if (!m_db)
        return out;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count FROM documents ORDER BY ingested_at DESC, title ASC", -1, &stmt, nullptr) != SQLITE_OK)
        return out;

    const QString normTag = tagFilter.trimmed().toLower().remove('#');
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const StoredDocument d = rowToDoc(stmt);
        if (normTag.isEmpty() || d.tags.contains(normTag))
            out.append(d);
    }
    sqlite3_finalize(stmt);
    return out;
}

bool VaultDB::getDocumentBySlug(const QString &slug, StoredDocument *outDoc) const {
    if (!m_db)
        return false;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count FROM documents WHERE slug = ? LIMIT 1", -1, &stmt, nullptr) != SQLITE_OK)
        return false;
    const QByteArray s = slug.toUtf8();
    sqlite3_bind_text(stmt, 1, s.constData(), s.size(), SQLITE_TRANSIENT);
    const bool found = (sqlite3_step(stmt) == SQLITE_ROW);
    if (found && outDoc)
        *outDoc = rowToDoc(stmt);
    sqlite3_finalize(stmt);
    return found;
}

QStringList VaultDB::allTags() const {
    QSet<QString> tags;
    if (!m_db)
        return {};
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT tags_json FROM documents", -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            for (const QString &t : jsonToTags(colText(stmt, 0)))
                tags.insert(t);
        }
        sqlite3_finalize(stmt);
    }
    QStringList sorted = tags.values();
    sorted.sort();
    return sorted;
}

QVector<QPair<StoredDocument, double>> VaultDB::findRelatedDocuments(int docId, int maxRelated, double minScore) const {
    QVector<QPair<StoredDocument, double>> out;
    if (!m_db)
        return out;

    StoredDocument target;
    QVector<float> targetVec;
    {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count,doc_embedding FROM documents WHERE id = ?", -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, docId);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                target = rowToDoc(stmt);
                targetVec = blobToVec(sqlite3_column_blob(stmt, 18), sqlite3_column_bytes(stmt, 18));
            }
            sqlite3_finalize(stmt);
        }
    }
    if (target.id <= 0)
        return out;

    const QSet<QString> targetTags(target.tags.begin(), target.tags.end());
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT id,slug,title,author,summary,tags_json,source_type,source_ref,canonical_url,content_hash,note_relpath,cover_relpath,source_relpath,date,ingested_at,ocr_pages,total_pages,word_count,doc_embedding FROM documents WHERE id != ?", -1, &stmt, nullptr) != SQLITE_OK)
        return out;
    sqlite3_bind_int(stmt, 1, docId);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const StoredDocument other = rowToDoc(stmt);
        const QVector<float> otherVec = blobToVec(sqlite3_column_blob(stmt, 18), sqlite3_column_bytes(stmt, 18));
        const double embSim = qMax(0.0, static_cast<double>(cosineSimilarity(targetVec, otherVec)));
        const QSet<QString> otherTags(other.tags.begin(), other.tags.end());
        const int inter = (targetTags & otherTags).size();
        const int uni = (targetTags | otherTags).size();
        const double tagSim = uni > 0 ? static_cast<double>(inter) / static_cast<double>(uni) : 0.0;
        const double score = 0.7 * embSim + 0.3 * tagSim;
        if (score >= minScore)
            out.append({other, score});
    }
    sqlite3_finalize(stmt);

    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    if (out.size() > maxRelated)
        out.resize(maxRelated);
    return out;
}

QVector<SearchHit> VaultDB::hybridSearch(const QString &query, int limit, const QString &tagFilter) const {
    QVector<SearchHit> results;
    if (!m_db || query.trimmed().isEmpty())
        return results;

    const QVector<StoredDocument> allDocs = listDocuments(tagFilter);
    if (allDocs.isEmpty())
        return results;

    QHash<int, StoredDocument> docsById;
    for (const StoredDocument &d : allDocs)
        docsById.insert(d.id, d);

    const double rrfK = 60.0;
    QHash<int, int> bm25Ranks;
    QHash<int, int> vecRanks;
    QHash<int, QString> chunkTexts;
    QHash<int, int> chunkDocMap;

    // 1. FTS5 BM25 ranking
    const QString ftsQ = sanitizeFtsQuery(query);
    if (!ftsQ.isEmpty()) {
        sqlite3_stmt *stmt = nullptr;
        const char *sql = "SELECT chunk_id, doc_id, content, bm25(chunks_fts, 4.0, 2.0, 3.0, 2.0, 1.0) AS r FROM chunks_fts WHERE chunks_fts MATCH ? ORDER BY r ASC LIMIT 60";
        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
            const QByteArray qBytes = ftsQ.toUtf8();
            sqlite3_bind_text(stmt, 1, qBytes.constData(), qBytes.size(), SQLITE_TRANSIENT);
            int rank = 1;
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                const int cid = sqlite3_column_int(stmt, 0);
                const int did = sqlite3_column_int(stmt, 1);
                if (!docsById.contains(did))
                    continue;
                bm25Ranks.insert(cid, rank++);
                chunkTexts.insert(cid, colText(stmt, 2));
                chunkDocMap.insert(cid, did);
            }
            sqlite3_finalize(stmt);
        }
    }

    // 2. Vector similarity ranking
    const QVector<float> qVec = computeLocalEmbedding(query);
    struct VecCand { int cid; int did; QString content; float sim; };
    QVector<VecCand> cands;
    {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, "SELECT id, doc_id, content, embedding FROM chunks WHERE embedding IS NOT NULL", -1, &stmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                const int did = sqlite3_column_int(stmt, 1);
                if (!docsById.contains(did))
                    continue;
                const QVector<float> vec = blobToVec(sqlite3_column_blob(stmt, 3), sqlite3_column_bytes(stmt, 3));
                const float sim = cosineSimilarity(vec, qVec);
                if (sim > 0.01f)
                    cands.append({sqlite3_column_int(stmt, 0), did, colText(stmt, 2), sim});
            }
            sqlite3_finalize(stmt);
        }
    }
    std::sort(cands.begin(), cands.end(), [](const VecCand &a, const VecCand &b) { return a.sim > b.sim; });
    const int topVec = qMin(60, cands.size());
    for (int i = 0; i < topVec; ++i) {
        vecRanks.insert(cands[i].cid, i + 1);
        if (!chunkTexts.contains(cands[i].cid))
            chunkTexts.insert(cands[i].cid, cands[i].content);
        chunkDocMap.insert(cands[i].cid, cands[i].did);
    }

    // 3. Reciprocal Rank Fusion (RRF), best chunk per document
    struct Best { double score; int cid; };
    QHash<int, Best> bestPerDoc;
    QSet<int> allCids;
    for (auto it = bm25Ranks.cbegin(); it != bm25Ranks.cend(); ++it) allCids.insert(it.key());
    for (auto it = vecRanks.cbegin(); it != vecRanks.cend(); ++it) allCids.insert(it.key());

    for (int cid : allCids) {
        double score = 0.0;
        if (bm25Ranks.contains(cid))
            score += 1.0 / (rrfK + bm25Ranks.value(cid));
        if (vecRanks.contains(cid))
            score += 1.0 / (rrfK + vecRanks.value(cid));
        const int did = chunkDocMap.value(cid);
        if (!bestPerDoc.contains(did) || score > bestPerDoc[did].score)
            bestPerDoc.insert(did, {score, cid});
    }

    QVector<QPair<int, Best>> ranked;
    for (auto it = bestPerDoc.cbegin(); it != bestPerDoc.cend(); ++it)
        ranked.append({it.key(), it.value()});
    std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.second.score > b.second.score; });

    const int n = qMin(limit, ranked.size());
    for (int i = 0; i < n; ++i) {
        const StoredDocument &doc = docsById[ranked[i].first];
        SearchHit hit;
        hit.docId = doc.id;
        hit.slug = doc.slug;
        hit.title = doc.title;
        hit.author = doc.author;
        hit.tags = doc.tags;
        hit.noteRelpath = doc.noteRelpath;
        hit.coverRelpath = doc.coverRelpath;
        hit.snippet = makeSnippet(chunkTexts.value(ranked[i].second.cid, doc.summary), query);
        hit.score = ranked[i].second.score;
        results.append(hit);
    }
    return results;
}

QVector<QPair<StoredDocument, QString>> VaultDB::retrieveForQA(const QString &question, int limit) const {
    QVector<QPair<StoredDocument, QString>> out;
    const QVector<SearchHit> hits = hybridSearch(question, limit);
    for (const SearchHit &h : hits) {
        StoredDocument doc;
        if (!getDocumentBySlug(h.slug, &doc))
            continue;
        QStringList pieces;
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, "SELECT heading, content FROM chunks WHERE doc_id = ? ORDER BY chunk_index ASC LIMIT 2", -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, doc.id);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                pieces.append("### " + colText(stmt, 0) + "\n" + colText(stmt, 1));
            }
            sqlite3_finalize(stmt);
        }
        out.append({doc, pieces.join("\n\n").left(2000)});
    }
    return out;
}

VaultStats VaultDB::stats() const {
    VaultStats s;
    if (!m_db)
        return s;
    auto countSql = [this](const char *sql) -> int {
        sqlite3_stmt *stmt = nullptr;
        int val = 0;
        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW)
                val = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        return val;
    };
    s.documents = countSql("SELECT COUNT(*) FROM documents");
    s.chunks = countSql("SELECT COUNT(*) FROM chunks");
    s.ocrPages = countSql("SELECT COALESCE(SUM(ocr_pages), 0) FROM documents");
    s.tags = allTags().size();
    return s;
}
