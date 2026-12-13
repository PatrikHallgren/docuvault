#include "backend.h"
#include "extractors.h"
#include "vaultwriter.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QSaveFile>
#include <QUrl>
#include <QtConcurrent/QtConcurrent>

namespace {

QVariantMap docToVariant(const VaultConfig &cfg, const StoredDocument &d) {
    const QString coverAbs = d.coverRelpath.isEmpty() ? QString() : (cfg.vaultPath + "/" + d.coverRelpath);
    return QVariantMap{
        {"id", d.id},
        {"slug", d.slug},
        {"title", d.title},
        {"author", d.author.isEmpty() ? "Unknown" : d.author},
        {"summary", d.summary},
        {"tags", d.tags},
        {"sourceType", d.sourceType.toUpper()},
        {"noteRelpath", d.noteRelpath},
        {"coverUrl", (!coverAbs.isEmpty() && QFileInfo::exists(coverAbs))
                         ? QUrl::fromLocalFile(coverAbs).toString()
                         : QString()},
        {"date", d.date},
        {"ocrPages", d.ocrPages},
        {"totalPages", d.totalPages},
        {"wordCount", d.wordCount},
    };
}

QString uniqueSlug(const VaultDB &db, const QString &base, const QString &existingSlug) {
    if (!existingSlug.isEmpty())
        return existingSlug;
    QString cand = base;
    int n = 2;
    while (db.getDocumentBySlug(cand, nullptr)) {
        cand = QString("%1-%2").arg(base).arg(n++);
    }
    return cand;
}

QString archiveOriginal(const VaultConfig &cfg, const ExtractedDocument &extracted, const QString &slug) {
    if (!cfg.archiveSources)
        return {};
    QString ext = QFileInfo(extracted.sourceFilename).suffix().toLower();
    if (ext.isEmpty()) {
        if (extracted.sourceType == "pdf") ext = "pdf";
        else if (extracted.sourceType == "epub") ext = "epub";
        else if (extracted.sourceType == "html") ext = "html";
        else ext = "md";
    }
    const QString fileName = slug + "." + ext;
    const QString dest = cfg.sourcesDir() + "/" + fileName;
    QDir().mkpath(cfg.sourcesDir());
    QSaveFile out(dest);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly))
        return {};
    out.write(extracted.rawBytes);
    if (!out.commit())
        return {};
    return "sources/" + fileName;
}

} // namespace

Backend::Backend(const QString &configPath, QObject *parent)
    : QObject(parent)
    , m_cfg(VaultConfig::load(configPath))
    , m_configPath(configPath)
    , m_picker(this) {
    ensureVaultStructure(m_cfg);
    refreshFromDisk();
    connect(&m_picker, &PortalFilePicker::pathPicked, this, [this](const QString &path, bool) {
        ingestTarget(path, false, false);
    });
    connect(&m_picker, &PortalFilePicker::failed, this, [this](const QString &err) {
        setStatus(err);
    });
}

Backend::Backend(const VaultConfig &cfg, std::shared_ptr<LLMClient> customLlm,
                 bool allowBrowserScreenshot, QObject *parent)
    : QObject(parent)
    , m_cfg(cfg)
    , m_customLlm(std::move(customLlm))
    , m_allowBrowserScreenshot(allowBrowserScreenshot)
    , m_picker(this) {
    ensureVaultStructure(m_cfg);
    refreshFromDisk();
    connect(&m_picker, &PortalFilePicker::pathPicked, this, [this](const QString &path, bool) {
        ingestTarget(path, false, false);
    });
    connect(&m_picker, &PortalFilePicker::failed, this, [this](const QString &err) {
        setStatus(err);
    });
}

void Backend::setActiveTag(const QString &tag) {
    if (m_activeTag == tag)
        return;
    m_activeTag = tag;
    emit activeTagChanged();
    refreshFromDisk();
}

void Backend::setBusy(bool b) {
    if (m_busy == b)
        return;
    m_busy = b;
    emit busyChanged();
}

void Backend::setStatus(const QString &msg) {
    if (m_statusMessage == msg)
        return;
    m_statusMessage = msg;
    emit statusMessageChanged();
}

void Backend::refreshFromDisk() {
    ensureVaultStructure(m_cfg);
    VaultDB db(m_cfg.dbPath());
    const QVector<StoredDocument> docs = db.listDocuments(m_activeTag);
    QVariantList list;
    list.reserve(docs.size());
    for (const StoredDocument &d : docs)
        list.append(docToVariant(m_cfg, d));
    m_documents = list;
    m_tags = db.allTags();
    m_stats = db.stats();
    emit documentsChanged();
    emit tagsChanged();
    emit statsChanged();
}

IngestResult Backend::ingestSingleExtracted(const ExtractedDocument &extracted, VaultDB &db,
                                            const LLMClient &llm, bool force, bool allowNearDuplicate) {
    IngestResult res;
    res.source = extracted.sourceRef;

    if (!extracted.ok) {
        res.status = "error";
        res.message = extracted.error;
        return res;
    }

    // Tier 1: Exact duplicate check
    const DuplicateCheck exact = db.checkExactDuplicate(extracted.contentHash, extracted.canonicalUrl);
    QString overwriteSlug;
    if (exact.status == DuplicateCheck::ExactDuplicate) {
        if (!force) {
            res.status = "skipped_exact";
            res.message = QString("Already in vault (%1): %2").arg(exact.reason, exact.existing.title);
            res.doc = exact.existing;
            return res;
        }
        overwriteSlug = exact.existing.slug;
    }

    // Chunk & compute local CPU embeddings
    const QVector<DocChunk> chunks = chunkMarkdown(extracted.markdownBody);
    const QVector<float> docEmbedding = computeLocalEmbedding(
        extracted.suggestedTitle + "\n\n" + extracted.markdownBody.left(4000));
    QVector<QVector<float>> chunkEmbeddings;
    chunkEmbeddings.reserve(chunks.size());
    for (const DocChunk &c : chunks)
        chunkEmbeddings.append(computeLocalEmbedding(c.heading + "\n" + c.content));

    // Tier 2: Near-duplicate check
    if (!force && !allowNearDuplicate) {
        const DuplicateCheck near = db.checkNearDuplicate(
            extracted.suggestedTitle, docEmbedding, m_cfg.nearDuplicateThreshold);
        if (near.status == DuplicateCheck::NearDuplicate) {
            res.status = "flagged_near_duplicate";
            res.message = QString("Near-duplicate of '%1' (%2). Enable Force to ingest anyway.")
                              .arg(near.existing.title, near.reason);
            res.doc = near.existing;
            return res;
        }
    }

    // LLM metadata & controlled evolving tagging
    const DocumentMetadata meta = llm.analyzeDocument(
        extracted.markdownBody, db.allTags(),
        extracted.suggestedTitle, extracted.suggestedAuthor,
        extracted.suggestedDate,
        extracted.canonicalUrl.isEmpty() ? extracted.sourceRef : extracted.canonicalUrl);

    const QString slug = uniqueSlug(db, slugifyTitle(meta.title), overwriteSlug);
    const QString coverFile = slug + ".png";
    const QString coverAbs = m_cfg.coversDir() + "/" + coverFile;
    createCoverImage(extracted, coverAbs, meta.title, meta.author, m_allowBrowserScreenshot);

    const QString sourceRel = archiveOriginal(m_cfg, extracted, slug);

    StoredDocument stored;
    stored.slug = slug;
    stored.title = meta.title;
    stored.author = meta.author;
    stored.summary = meta.summary;
    stored.tags = meta.tags;
    stored.sourceType = extracted.sourceType;
    stored.sourceRef = extracted.sourceRef;
    stored.canonicalUrl = extracted.canonicalUrl;
    stored.contentHash = extracted.contentHash;
    stored.noteRelpath = "documents/" + slug + ".md";
    stored.coverRelpath = "assets/covers/" + coverFile;
    stored.sourceRelpath = sourceRel;
    stored.date = meta.date;
    stored.ingestedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    stored.ocrPages = extracted.ocrPages;
    stored.totalPages = extracted.totalPages;
    stored.wordCount = extracted.markdownBody.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts).size();

    stored = db.upsertDocument(stored, chunks, docEmbedding, chunkEmbeddings);
    const auto related = db.findRelatedDocuments(stored.id, m_cfg.maxRelatedDocs, m_cfg.minRelatedScore);
    writeDocumentNote(m_cfg, stored, extracted.markdownBody, related);

    res.status = overwriteSlug.isEmpty() ? "ingested" : "updated";
    res.message = "Saved to " + stored.noteRelpath;
    res.doc = stored;
    return res;
}

QVector<IngestResult> Backend::ingestTargetSync(const QString &target, bool force,
                                                bool allowNearDuplicate, bool crawlLinks) {
    ensureVaultStructure(m_cfg);
    VaultDB db(m_cfg.dbPath());
    std::shared_ptr<LLMClient> llmHolder = m_customLlm ? m_customLlm : std::make_shared<LLMClient>(m_cfg);
    const LLMClient &llm = *llmHolder;

    QVector<IngestResult> results;
    bool anyWritten = false;
    const QString trimmed = target.trimmed();

    if (trimmed.startsWith("http://") || trimmed.startsWith("https://")) {
        const QString canon = canonicalizeUrl(trimmed);
        if (!force && !crawlLinks) {
            const DuplicateCheck exact = db.checkExactDuplicate(QString(), canon);
            if (exact.status == DuplicateCheck::ExactDuplicate) {
                results.append({trimmed, "skipped_exact", "Already in vault: " + exact.existing.title, exact.existing});
                return results;
            }
        }
        const ExtractedDocument mainDoc = extractUrl(trimmed, m_cfg, &llm, crawlLinks);
        const IngestResult mainRes = ingestSingleExtracted(mainDoc, db, llm, force, allowNearDuplicate);
        if (mainRes.status == "ingested" || mainRes.status == "updated")
            anyWritten = true;
        results.append(mainRes);

        if (crawlLinks && mainDoc.ok) {
            for (const QString &childUrl : mainDoc.extraLinks) {
                const ExtractedDocument childDoc = extractUrl(childUrl, m_cfg, &llm, false);
                const IngestResult childRes = ingestSingleExtracted(childDoc, db, llm, force, allowNearDuplicate);
                if (childRes.status == "ingested" || childRes.status == "updated")
                    anyWritten = true;
                results.append(childRes);
            }
        }
    } else {
        const QFileInfo fi(trimmed);
        if (!fi.exists()) {
            results.append({trimmed, "error", "Path does not exist: " + trimmed, {}});
            return results;
        }
        QStringList files;
        if (fi.isFile()) {
            if (isSupportedExtension(fi.absoluteFilePath()))
                files << fi.absoluteFilePath();
            else {
                results.append({trimmed, "error", "Unsupported file type (expected PDF, EPUB, HTML, or Markdown).", {}});
                return results;
            }
        } else {
            QDirIterator it(fi.absoluteFilePath(), QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString p = it.next();
                if (p.contains("/."))
                    continue;
                if (isSupportedExtension(p))
                    files << p;
            }
            files.sort();
        }
        if (files.isEmpty()) {
            results.append({trimmed, "error", "No supported PDF, EPUB, HTML, or Markdown files found.", {}});
            return results;
        }

        for (const QString &filePath : files) {
            if (!force) {
                QFile f(filePath);
                if (f.open(QIODevice::ReadOnly)) {
                    const QString rawHash = sha256Hex(f.readAll());
                    const DuplicateCheck exact = db.checkExactDuplicate(rawHash);
                    if (exact.status == DuplicateCheck::ExactDuplicate) {
                        results.append({filePath, "skipped_exact", "Already in vault: " + exact.existing.title, exact.existing});
                        continue;
                    }
                }
            }
            const ExtractedDocument extracted = extractFile(filePath, m_cfg, &llm);
            const IngestResult r = ingestSingleExtracted(extracted, db, llm, force, allowNearDuplicate);
            if (r.status == "ingested" || r.status == "updated")
                anyWritten = true;
            results.append(r);
        }
    }

    if (anyWritten)
        rebuildVaultGraphAndIndex(m_cfg, db);
    return results;
}

QVector<SearchHit> Backend::searchSync(const QString &query, int limit, const QString &tag) {
    VaultDB db(m_cfg.dbPath());
    return db.hybridSearch(query, limit, tag);
}

QString Backend::askSync(const QString &question, int limit) {
    VaultDB db(m_cfg.dbPath());
    const auto excerpts = db.retrieveForQA(question, limit);
    std::shared_ptr<LLMClient> llmHolder = m_customLlm ? m_customLlm : std::make_shared<LLMClient>(m_cfg);
    return llmHolder->answerQuestion(question, excerpts);
}

QPair<int, int> Backend::rebuildSync() {
    VaultDB db(m_cfg.dbPath());
    return rebuildVaultGraphAndIndex(m_cfg, db);
}

void Backend::pickFolderToIngest() {
    m_picker.pickFolder(tr("Choose folder to ingest"));
}

void Backend::pickFileToIngest() {
    m_picker.pickFile(tr("Choose document to ingest"));
}

void Backend::ingestTarget(const QString &target, bool force, bool crawlLinks) {
    if (m_busy || target.trimmed().isEmpty())
        return;
    setBusy(true);
    setStatus(tr("Ingesting %1…").arg(target.trimmed()));

    // Keep the app alive until background ingestion finishes even if the window closes.
    auto locker = std::make_shared<QEventLoopLocker>();
    (void)QtConcurrent::run([this, target, force, crawlLinks, locker]() {
        const auto outcomes = ingestTargetSync(target, force, false, crawlLinks);
        int okCount = 0, skipCount = 0, nearCount = 0, errCount = 0;
        QString firstError;
        for (const auto &o : outcomes) {
            if (o.status == "ingested" || o.status == "updated") ++okCount;
            else if (o.status == "skipped_exact") ++skipCount;
            else if (o.status == "flagged_near_duplicate") ++nearCount;
            else {
                ++errCount;
                if (firstError.isEmpty()) firstError = o.message;
            }
        }
        QString summary;
        if (errCount > 0 && okCount == 0 && skipCount == 0 && nearCount == 0) {
            summary = firstError;
        } else {
            summary = QString("Ingested: %1 · Skipped duplicates: %2 · Near-duplicates: %3 · Errors: %4")
                          .arg(okCount)
                          .arg(skipCount)
                          .arg(nearCount)
                          .arg(errCount);
        }
        QMetaObject::invokeMethod(this, [this, summary]() {
            refreshFromDisk();
            setBusy(false);
            setStatus(summary);
        }, Qt::QueuedConnection);
    });
}

void Backend::search(const QString &query) {
    const QVector<SearchHit> hits = searchSync(query, 15, m_activeTag);
    QVariantList list;
    list.reserve(hits.size());
    for (const SearchHit &h : hits) {
        const QString coverAbs = h.coverRelpath.isEmpty() ? QString() : (m_cfg.vaultPath + "/" + h.coverRelpath);
        list.append(QVariantMap{
            {"slug", h.slug},
            {"title", h.title},
            {"author", h.author.isEmpty() ? "Unknown" : h.author},
            {"tags", h.tags},
            {"noteRelpath", h.noteRelpath},
            {"coverUrl", (!coverAbs.isEmpty() && QFileInfo::exists(coverAbs))
                             ? QUrl::fromLocalFile(coverAbs).toString()
                             : QString()},
            {"snippet", h.snippet},
            {"score", QString::number(h.score, 'f', 4)},
        });
    }
    m_searchResults = list;
    emit searchResultsChanged();
}

void Backend::askVault(const QString &question) {
    if (m_busy || question.trimmed().isEmpty())
        return;
    setBusy(true);
    setStatus(tr("Querying local LLM…"));
    auto locker = std::make_shared<QEventLoopLocker>();
    (void)QtConcurrent::run([this, question, locker]() {
        const QString ans = askSync(question, 6);
        QMetaObject::invokeMethod(this, [this, ans]() {
            m_qaAnswer = ans;
            emit qaAnswerChanged();
            setBusy(false);
            setStatus(tr("Answer ready."));
        }, Qt::QueuedConnection);
    });
}

void Backend::rebuildVault() {
    if (m_busy)
        return;
    setBusy(true);
    setStatus(tr("Rebuilding links and index…"));
    auto locker = std::make_shared<QEventLoopLocker>();
    (void)QtConcurrent::run([this, locker]() {
        const auto counts = rebuildSync();
        QMetaObject::invokeMethod(this, [this, counts]() {
            refreshFromDisk();
            setBusy(false);
            setStatus(tr("Rebuilt %1 documents and %2 topic maps.").arg(counts.first).arg(counts.second));
        }, Qt::QueuedConnection);
    });
}

void Backend::checkLlmHealth() {
    (void)QtConcurrent::run([this]() {
        std::shared_ptr<LLMClient> llmHolder = m_customLlm ? m_customLlm : std::make_shared<LLMClient>(m_cfg);
        const auto res = llmHolder->healthCheck();
        QMetaObject::invokeMethod(this, [this, res]() {
            m_llmConnected = res.first;
            m_llmStatusText = res.second;
            emit llmStatusChanged();
        }, Qt::QueuedConnection);
    });
}

void Backend::openNoteInObsidian(const QString &noteRelpath) {
    if (noteRelpath.isEmpty())
        return;
    const QString fullPath = m_cfg.vaultPath + "/" + noteRelpath;
    QDesktopServices::openUrl(QUrl::fromLocalFile(fullPath));
}

void Backend::openVaultFolder() {
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_cfg.vaultPath));
}

void Backend::saveSettings(const QString &vaultPath, const QString &llmBaseUrl,
                           const QString &llmApiKey, const QString &llmModel,
                           const QString &ocrEngine) {
    if (!vaultPath.trimmed().isEmpty()) m_cfg.vaultPath = QDir::cleanPath(vaultPath.trimmed());
    if (!llmBaseUrl.trimmed().isEmpty()) m_cfg.llmBaseUrl = llmBaseUrl.trimmed();
    m_cfg.llmApiKey = llmApiKey.trimmed();
    if (!llmModel.trimmed().isEmpty()) m_cfg.llmModel = llmModel.trimmed();
    if (!ocrEngine.trimmed().isEmpty()) m_cfg.ocrEngine = ocrEngine.trimmed();

    if (m_cfg.save(m_configPath)) {
        emit configChanged();
        refreshFromDisk();
        checkLlmHealth();
        setStatus(tr("Settings saved."));
    } else {
        setStatus(tr("Failed to save settings."));
    }
}
