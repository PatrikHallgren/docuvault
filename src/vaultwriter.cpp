#include "vaultwriter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace {

bool atomicWriteUtf8(const QString &path, const QString &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    out.write(content.toUtf8());
    return out.commit();
}

QString yamlQuote(QString text) {
    text.replace("\\", "\\\\");
    text.replace("\"", "\\\"");
    text.replace("\n", " ");
    return "\"" + text + "\"";
}

QString titleCaseTag(const QString &tag) {
    QStringList parts = tag.split('-', Qt::SkipEmptyParts);
    for (QString &p : parts) {
        if (!p.isEmpty())
            p[0] = p[0].toUpper();
    }
    return parts.join(' ');
}

QString renderRelatedBlock(const StoredDocument &doc,
                           const QVector<QPair<StoredDocument, double>> &related) {
    QStringList lines;
    lines << "<!-- DOCVAULT:RELATED:START -->"
          << "---"
          << ""
          << "## Related Documents"
          << "";

    if (!related.isEmpty()) {
        const QSet<QString> docTags(doc.tags.begin(), doc.tags.end());
        for (const auto &pair : related) {
            const StoredDocument &other = pair.first;
            QStringList shared;
            for (const QString &t : other.tags) {
                if (docTags.contains(t))
                    shared.append(t);
            }
            shared.sort();
            QString noteLink = other.noteRelpath;
            if (noteLink.endsWith(".md"))
                noteLink.chop(3);
            const QString sharedHint = shared.isEmpty() ? QString()
                                                        : QString(" — *shared: %1*").arg(shared.join(", "));
            lines << QString("- [[%1|%2]]%3 *(match %4%)*")
                         .arg(noteLink, other.title, sharedHint)
                         .arg(qRound(pair.second * 100.0));
        }
    } else {
        lines << "- *No closely related documents yet.*";
    }

    lines << "" << "## Topic Maps" << "";
    for (const QString &tag : doc.tags)
        lines << QString("- [[topics/%1|%2]]").arg(tag, titleCaseTag(tag));
    lines << "<!-- DOCVAULT:RELATED:END -->";
    return lines.join('\n');
}

} // namespace

QString slugifyTitle(const QString &text, int maxLen) {
    static const QRegularExpression nonAlnum("[^a-z0-9]+");
    static const QRegularExpression multiDash("-{2,}");
    QString slug = text.toLower().replace(nonAlnum, "-");
    slug.replace(multiDash, "-");
    while (slug.startsWith('-')) slug.remove(0, 1);
    while (slug.endsWith('-')) slug.chop(1);
    if (slug.size() > maxLen) {
        slug = slug.left(maxLen);
        while (slug.endsWith('-')) slug.chop(1);
    }
    return slug.isEmpty() ? QString("document") : slug;
}

void ensureVaultStructure(const VaultConfig &cfg) {
    QDir().mkpath(cfg.vaultPath);
    QDir().mkpath(cfg.documentsDir());
    QDir().mkpath(cfg.coversDir());
    QDir().mkpath(cfg.sourcesDir());
    QDir().mkpath(cfg.topicsDir());
    QDir().mkpath(QFileInfo(cfg.dbPath()).absolutePath());
}

QString buildIntraFileToc(const QString &markdownBody) {
    static const QRegularExpression headingRe("^(#{2,4})\\s+(.+?)\\s*$");
    QVector<QPair<int, QString>> headings;
    bool inFence = false;
    for (const QString &line : markdownBody.split('\n')) {
        if (line.trimmed().startsWith("```")) {
            inFence = !inFence;
            continue;
        }
        if (inFence)
            continue;
        const auto m = headingRe.match(line);
        if (m.hasMatch()) {
            const int level = m.captured(1).size();
            QString title = m.captured(2).trimmed();
            while (title.endsWith('#'))
                title.chop(1);
            title = title.trimmed();
            const QString low = title.toLower();
            if (low == "table of contents" || low == "related documents" || low == "topic maps")
                continue;
            headings.append({level, title});
        }
    }
    if (headings.size() < 2)
        return {};

    int minLevel = headings.first().first;
    for (const auto &h : headings)
        minLevel = qMin(minLevel, h.first);

    QStringList lines;
    lines << "## Table of Contents" << "";
    const int cap = qMin(40, headings.size());
    for (int i = 0; i < cap; ++i) {
        const QString indent(2 * (headings[i].first - minLevel), ' ');
        QString anchor = headings[i].second;
        anchor.replace('|', "\\|");
        anchor.remove('[');
        anchor.remove(']');
        lines << QString("%1- [[#%2]]").arg(indent, anchor);
    }
    return lines.join('\n');
}

bool writeDocumentNote(const VaultConfig &cfg, const StoredDocument &doc,
                       const QString &markdownBody,
                       const QVector<QPair<StoredDocument, double>> &related) {
    QStringList fm;
    fm << "---"
       << "title: " + yamlQuote(doc.title)
       << "author: " + yamlQuote(doc.author.isEmpty() ? "Unknown" : doc.author)
       << "date: " + yamlQuote(doc.date)
       << "tags:";
    for (const QString &t : doc.tags)
        fm << "  - " + t;
    fm << "summary: " + yamlQuote(doc.summary)
       << "source_type: " + doc.sourceType
       << "source: " + yamlQuote(doc.canonicalUrl.isEmpty() ? doc.sourceRef : doc.canonicalUrl)
       << "archived_source: " + yamlQuote(doc.sourceRelpath)
       << "cover: " + yamlQuote(doc.coverRelpath)
       << "content_hash: " + yamlQuote(doc.contentHash)
       << "ingested_at: " + yamlQuote(doc.ingestedAt)
       << "ocr_pages: " + QString::number(doc.ocrPages)
       << "total_pages: " + QString::number(doc.totalPages)
       << "---"
       << "";

    if (!doc.coverRelpath.isEmpty())
        fm << QString("![[%1|640]]").arg(doc.coverRelpath) << "";

    fm << "# " + doc.title << "";

    QStringList metaBits;
    if (!doc.author.isEmpty()) metaBits << "**Author:** " + doc.author;
    if (!doc.date.isEmpty()) metaBits << "**Date:** " + doc.date;
    if (!doc.tags.isEmpty()) {
        QStringList hashTags;
        for (const QString &t : doc.tags) hashTags << "#" + t;
        metaBits << "**Tags:** " + hashTags.join(' ');
    }
    if (!doc.sourceRelpath.isEmpty())
        metaBits << QString("**Original:** [[%1|Source File]]").arg(doc.sourceRelpath);
    else if (!doc.canonicalUrl.isEmpty())
        metaBits << QString("**Source:** [%1](%1)").arg(doc.canonicalUrl);
    if (!metaBits.isEmpty())
        fm << "> " + metaBits.join(" | ") << "";

    if (!doc.summary.isEmpty())
        fm << "> [!summary]\n> " + doc.summary << "";

    const QString toc = buildIntraFileToc(markdownBody);
    if (!toc.isEmpty())
        fm << toc << "";

    fm << markdownBody.trimmed() << "" << renderRelatedBlock(doc, related) << "";

    return atomicWriteUtf8(cfg.vaultPath + "/" + doc.noteRelpath, fm.join('\n'));
}

bool updateNoteRelatedLinks(const VaultConfig &cfg, const StoredDocument &doc,
                            const QVector<QPair<StoredDocument, double>> &related) {
    const QString path = cfg.vaultPath + "/" + doc.noteRelpath;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    const QString content = QString::fromUtf8(f.readAll());
    f.close();

    static const QRegularExpression blockRe(
        "\\n*<!-- DOCVAULT:RELATED:START -->.*?<!-- DOCVAULT:RELATED:END -->\\s*$",
        QRegularExpression::DotMatchesEverythingOption);
    const QString block = renderRelatedBlock(doc, related);
    QString updated;
    if (blockRe.match(content).hasMatch()) {
        updated = content;
        updated.replace(blockRe, "\n\n" + block + "\n");
    } else {
        updated = content.trimmed() + "\n\n" + block + "\n";
    }
    return atomicWriteUtf8(path, updated);
}

int rebuildTopicMocs(const VaultConfig &cfg, const QVector<StoredDocument> &docs) {
    QMap<QString, QVector<StoredDocument>> byTag;
    QMap<QString, QSet<QString>> coTags;
    for (const StoredDocument &doc : docs) {
        for (const QString &t : doc.tags) {
            byTag[t].append(doc);
            for (const QString &other : doc.tags) {
                if (other != t)
                    coTags[t].insert(other);
            }
        }
    }

    QDir topicsDir(cfg.topicsDir());
    topicsDir.mkpath(".");
    for (const QFileInfo &fi : topicsDir.entryInfoList({"*.md"}, QDir::Files)) {
        if (!byTag.contains(fi.baseName()))
            QFile::remove(fi.absoluteFilePath());
    }

    int count = 0;
    for (auto it = byTag.cbegin(); it != byTag.cend(); ++it) {
        const QString &tag = it.key();
        QVector<StoredDocument> tagDocs = it.value();
        std::sort(tagDocs.begin(), tagDocs.end(), [](const StoredDocument &a, const StoredDocument &b) {
            return a.title.toLower() < b.title.toLower();
        });
        const QString pretty = titleCaseTag(tag);
        QStringList lines;
        lines << "---"
              << "title: " + yamlQuote("Topic: " + pretty)
              << "type: topic-moc"
              << "tag: " + tag
              << "document_count: " + QString::number(tagDocs.size())
              << "---"
              << ""
              << "# " + pretty
              << ""
              << "Back to [[Index|Master Vault Index]]."
              << ""
              << "| Cover | Document | Author | Summary |"
              << "| :--- | :--- | :--- | :--- |";
        for (const StoredDocument &d : tagDocs) {
            const QString coverCell = d.coverRelpath.isEmpty() ? QString() : QString("![[%1|90]]").arg(d.coverRelpath);
            QString noteLink = d.noteRelpath;
            if (noteLink.endsWith(".md")) noteLink.chop(3);
            QString author = d.author.isEmpty() ? "Unknown" : d.author;
            author.replace('|', "\\|");
            QString summary = d.summary.simplified().left(140);
            summary.replace('|', "\\|");
            lines << QString("| %1 | [[%2|%3]] | %4 | %5 |")
                         .arg(coverCell, noteLink, d.title, author, summary);
        }
        QStringList relatedTopics = coTags.value(tag).values();
        relatedTopics.sort();
        if (!relatedTopics.isEmpty()) {
            lines << "" << "## Connected Topics" << "";
            for (const QString &other : relatedTopics.mid(0, 15))
                lines << QString("- [[topics/%1|%2]]").arg(other, titleCaseTag(other));
        }
        lines << "";
        if (atomicWriteUtf8(cfg.topicsDir() + "/" + tag + ".md", lines.join('\n')))
            ++count;
    }
    return count;
}

bool rebuildMasterIndex(const VaultConfig &cfg, const QVector<StoredDocument> &docs) {
    QSet<QString> tagSet;
    for (const StoredDocument &d : docs) {
        for (const QString &t : d.tags)
            tagSet.insert(t);
    }
    QStringList allTags = tagSet.values();
    allTags.sort();

    QVector<StoredDocument> sortedDocs = docs;
    std::sort(sortedDocs.begin(), sortedDocs.end(), [](const StoredDocument &a, const StoredDocument &b) {
        return a.title.toLower() < b.title.toLower();
    });

    QStringList lines;
    lines << "---"
          << "title: \"DocVaultOmarchy Index\""
          << "type: vault-index"
          << "document_count: " + QString::number(docs.size())
          << "---"
          << ""
          << "# DocVaultOmarchy — Document Index"
          << ""
          << QString("**Documents:** %1 | **Topics:** %2 | **Interactive View:** [[DocVault.base|Open Obsidian Base]]")
                 .arg(docs.size())
                 .arg(allTags.size())
          << "";

    if (!allTags.isEmpty()) {
        QStringList topicLinks;
        for (const QString &t : allTags)
            topicLinks << QString("[[topics/%1|%2]]").arg(t, titleCaseTag(t));
        lines << "## Topic Tree" << "" << topicLinks.join(" · ") << "";
    }

    lines << "## All Documents"
          << ""
          << "| Front Page | Title | Author | Tags |"
          << "| :--- | :--- | :--- | :--- |";

    for (const StoredDocument &d : sortedDocs) {
        const QString coverCell = d.coverRelpath.isEmpty() ? QString() : QString("![[%1|110]]").arg(d.coverRelpath);
        QString noteLink = d.noteRelpath;
        if (noteLink.endsWith(".md")) noteLink.chop(3);
        QString safeTitle = d.title;
        safeTitle.replace('|', ' ');
        QString author = d.author.isEmpty() ? "Unknown" : d.author;
        author.replace('|', "\\|");
        QStringList tagBits;
        for (const QString &t : d.tags) tagBits << "#" + t;
        lines << QString("| %1 | [[%2|%3]] | %4 | %5 |")
                     .arg(coverCell, noteLink, safeTitle, author, tagBits.join(' '));
    }
    lines << "";
    return atomicWriteUtf8(cfg.indexMdPath(), lines.join('\n'));
}

bool writeObsidianBase(const VaultConfig &cfg) {
    static const char *baseYaml = R"YAML(filters:
  and:
    - file.inFolder("documents")
    - file.ext == "md"
properties:
  title:
    displayName: Title
  author:
    displayName: Author
  tags:
    displayName: Tags
  date:
    displayName: Date
  source_type:
    displayName: Type
  summary:
    displayName: Summary
views:
  - type: cards
    name: Document Gallery
    image: note.cover
    imageFit: cover
    order:
      - title
      - author
      - tags
      - date
  - type: table
    name: Document Table
    order:
      - title
      - author
      - tags
      - source_type
      - date
      - ingested_at
)YAML";
    return atomicWriteUtf8(cfg.baseFilePath(), QString::fromUtf8(baseYaml));
}

QPair<int, int> rebuildVaultGraphAndIndex(const VaultConfig &cfg, const VaultDB &db) {
    ensureVaultStructure(cfg);
    const QVector<StoredDocument> docs = db.listDocuments();
    for (const StoredDocument &d : docs) {
        const auto related = db.findRelatedDocuments(d.id, cfg.maxRelatedDocs, cfg.minRelatedScore);
        updateNoteRelatedLinks(cfg, d, related);
    }
    const int topicCount = rebuildTopicMocs(cfg, docs);
    rebuildMasterIndex(cfg, docs);
    writeObsidianBase(cfg);
    return {docs.size(), topicCount};
}
