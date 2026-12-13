#include "extractors.h"
#include "pdfquality.h"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrl>
#include <QXmlStreamReader>

namespace {

QString runProcessStdout(const QString &program, const QStringList &args, int timeoutMs = 60000, int *exitCode = nullptr) {
    QProcess proc;
    proc.start(program, args);
    if (!proc.waitForStarted(5000)) {
        if (exitCode) *exitCode = -1;
        return {};
    }
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(2000);
        if (exitCode) *exitCode = -2;
        return {};
    }
    if (exitCode) *exitCode = proc.exitCode();
    return QString::fromUtf8(proc.readAllStandardOutput());
}

QString decodeHtmlEntities(QString s) {
    s.replace("&nbsp;", " ");
    s.replace("&amp;", "&");
    s.replace("&lt;", "<");
    s.replace("&gt;", ">");
    s.replace("&quot;", "\"");
    s.replace("&#39;", "'");
    s.replace("&apos;", "'");
    s.replace("&mdash;", "—");
    s.replace("&ndash;", "–");
    return s;
}

QString htmlFragmentToMarkdown(QString html) {
    // Strip scripts, styles, nav, footer, aside, svg
    static const QRegularExpression dropBlocks(
        "<(script|style|noscript|svg|nav|footer|aside|form|iframe)[^>]*>.*?</\\1>",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    html.replace(dropBlocks, "\n");

    // Headings
    for (int level = 1; level <= 6; ++level) {
        const QRegularExpression hRe(
            QString("<h%1[^>]*>(.*?)</h%1>").arg(level),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        const QString prefix(level, '#');
        auto it = hRe.globalMatch(html);
        QString out;
        int last = 0;
        while (it.hasNext()) {
            const auto m = it.next();
            out += html.mid(last, m.capturedStart() - last);
            QString inner = m.captured(1);
            inner.replace(QRegularExpression("<[^>]+>"), "");
            inner = decodeHtmlEntities(inner).simplified();
            if (!inner.isEmpty())
                out += "\n\n" + prefix + " " + inner + "\n\n";
            last = m.capturedEnd();
        }
        out += html.mid(last);
        html = out;
    }

    // Links: <a href="...">text</a>
    static const QRegularExpression linkRe(
        "<a\\s+[^>]*href=[\"']([^\"']+)[\"'][^>]*>(.*?)</a>",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    {
        auto it = linkRe.globalMatch(html);
        QString out;
        int last = 0;
        while (it.hasNext()) {
            const auto m = it.next();
            out += html.mid(last, m.capturedStart() - last);
            QString label = m.captured(2);
            label.replace(QRegularExpression("<[^>]+>"), "");
            label = decodeHtmlEntities(label).simplified();
            const QString href = m.captured(1).trimmed();
            if (!label.isEmpty() && href.startsWith("http"))
                out += QString("[%1](%2)").arg(label, href);
            else
                out += label;
            last = m.capturedEnd();
        }
        out += html.mid(last);
        html = out;
    }

    // Lists, paragraphs, line breaks, pre/code
    html.replace(QRegularExpression("<pre[^>]*><code[^>]*>", QRegularExpression::CaseInsensitiveOption), "\n\n```\n");
    html.replace(QRegularExpression("</code></pre>", QRegularExpression::CaseInsensitiveOption), "\n```\n\n");
    html.replace(QRegularExpression("<code[^>]*>(.*?)</code>", QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption), "`\\1`");
    html.replace(QRegularExpression("<li[^>]*>", QRegularExpression::CaseInsensitiveOption), "\n- ");
    html.replace(QRegularExpression("<br\\s*/?>", QRegularExpression::CaseInsensitiveOption), "\n");
    html.replace(QRegularExpression("</(p|div|section|article|blockquote|tr|li|ul|ol)>", QRegularExpression::CaseInsensitiveOption), "\n\n");
    html.replace(QRegularExpression("<(strong|b)[^>]*>(.*?)</\\1>", QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption), "**\\2**");
    html.replace(QRegularExpression("<(em|i)[^>]*>(.*?)</\\1>", QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption), "*\\2*");

    // Strip remaining tags
    html.replace(QRegularExpression("<[^>]+>"), "");
    html = decodeHtmlEntities(html);
    html.replace("\r\n", "\n");
    html.replace(QRegularExpression("[ \\t]+\\n"), "\n");
    html.replace(QRegularExpression("\\n{3,}"), "\n\n");
    return html.trimmed();
}

QByteArray fetchHttpBytes(const QString &url, QString *contentTypeOut = nullptr, QString *finalUrlOut = nullptr, QString *errOut = nullptr) {
    QNetworkAccessManager nam;
    QNetworkRequest req{QUrl(url)};
    req.setRawHeader("User-Agent", "DocuVault/0.1 (+https://github.com/PatrikHallgren/docuvault)");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(30000);
    loop.exec();

    if (!reply->isFinished()) {
        reply->abort();
        reply->deleteLater();
        if (errOut) *errOut = "HTTP request timed out";
        return {};
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray data = reply->readAll();
    if (contentTypeOut)
        *contentTypeOut = reply->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
    if (finalUrlOut)
        *finalUrlOut = reply->url().toString();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (status < 200 || status >= 400) {
        if (errOut) *errOut = status > 0 ? QString("HTTP %1").arg(status) : errStr;
        return {};
    }
    return data;
}

QString runTesseractOnPng(const QString &pngPath) {
    if (QStandardPaths::findExecutable("tesseract").isEmpty())
        return {};
    int code = 0;
    const QString out = runProcessStdout("tesseract", {pngPath, "stdout", "--psm", "3"}, 60000, &code);
    return code == 0 ? out.trimmed() : QString();
}

QString niceTitleFromFilename(const QString &filename) {
    QString base = QFileInfo(filename).completeBaseName();
    base.replace('_', ' ');
    base.replace('-', ' ');
    return base.simplified();
}

ExtractedDocument extractPdf(const QByteArray &rawBytes, const QString &sourceRef,
                             const QString &sourceFilename, const VaultConfig &cfg,
                             const LLMClient *llm, const QString &canonicalUrl = QString()) {
    ExtractedDocument doc;
    doc.sourceType = "pdf";
    doc.sourceRef = sourceRef;
    doc.rawBytes = rawBytes;
    doc.contentHash = sha256Hex(rawBytes);
    doc.sourceFilename = sourceFilename;
    doc.canonicalUrl = canonicalUrl;

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        doc.error = "Failed to create temporary directory for PDF extraction.";
        return doc;
    }
    const QString pdfPath = tmpDir.filePath("input.pdf");
    QFile f(pdfPath);
    if (!f.open(QIODevice::WriteOnly)) {
        doc.error = "Failed to stage PDF for extraction.";
        return doc;
    }
    f.write(rawBytes);
    f.close();

    // Metadata & page count via pdfinfo
    int infoCode = 0;
    const QString infoOut = runProcessStdout("pdfinfo", {pdfPath}, 15000, &infoCode);
    int totalPages = 1;
    if (infoCode == 0) {
        for (const QString &line : infoOut.split('\n')) {
            if (line.startsWith("Title:")) doc.suggestedTitle = line.mid(6).trimmed();
            else if (line.startsWith("Author:")) doc.suggestedAuthor = line.mid(7).trimmed();
            else if (line.startsWith("Pages:")) totalPages = qMax(1, line.mid(6).trimmed().toInt());
            else if (line.startsWith("CreationDate:")) {
                const auto m = QRegularExpression("\\b(19|20)\\d{2}\\b").match(line);
                if (m.hasMatch()) doc.suggestedDate = m.captured(0);
            }
        }
    }
    if (doc.suggestedTitle.isEmpty())
        doc.suggestedTitle = niceTitleFromFilename(sourceFilename);
    doc.totalPages = totalPages;

    // Render page 1 as front-page cover image via pdftoppm
    if (!QStandardPaths::findExecutable("pdftoppm").isEmpty()) {
        const QString coverPrefix = tmpDir.filePath("cover");
        runProcessStdout("pdftoppm", {"-png", "-r", "150", "-f", "1", "-l", "1", "-singlefile", pdfPath, coverPrefix}, 30000);
        QFile coverFile(coverPrefix + ".png");
        if (coverFile.open(QIODevice::ReadOnly))
            doc.coverBytes = coverFile.readAll();
    }

    // Per-page hybrid extraction: pdftotext -> quality check -> Vision LLM / Tesseract OCR fallback
    QStringList sections;
    const bool hasPdftotext = !QStandardPaths::findExecutable("pdftotext").isEmpty();
    const bool hasPdftoppm = !QStandardPaths::findExecutable("pdftoppm").isEmpty();

    for (int p = 1; p <= totalPages; ++p) {
        QString directText;
        if (hasPdftotext) {
            directText = runProcessStdout("pdftotext", {"-f", QString::number(p), "-l", QString::number(p), pdfPath, "-"}, 20000).trimmed();
        }
        const QualityReport qr = assessPageTextQuality(directText, /*hasImages=*/directText.size() < 40, cfg.ocrMinQualityScore);
        QString pageText = directText;

        if (!qr.isClean && hasPdftoppm) {
            const QString pagePrefix = tmpDir.filePath(QString("page_%1").arg(p));
            runProcessStdout("pdftoppm", {"-png", "-r", "200", "-f", QString::number(p), "-l", QString::number(p), "-singlefile", pdfPath, pagePrefix}, 30000);
            const QString pngPath = pagePrefix + ".png";
            QFile imgFile(pngPath);
            if (imgFile.open(QIODevice::ReadOnly)) {
                const QByteArray pngBytes = imgFile.readAll();
                QString ocrText;
                if ((cfg.ocrEngine == "auto" || cfg.ocrEngine == "vision_llm") && llm) {
                    ocrText = llm->ocrImage(pngBytes, p).trimmed();
                }
                if (ocrText.isEmpty() && (cfg.ocrEngine == "auto" || cfg.ocrEngine == "tesseract")) {
                    ocrText = runTesseractOnPng(pngPath);
                }
                if (!ocrText.isEmpty()) {
                    pageText = ocrText;
                    ++doc.ocrPages;
                }
            }
        }

        if (!pageText.isEmpty()) {
            if (totalPages > 1)
                sections << QString("## Page %1\n\n%2").arg(p).arg(pageText);
            else
                sections << pageText;
        }
    }

    doc.markdownBody = sections.join("\n\n").trimmed();
    if (doc.markdownBody.isEmpty()) {
        doc.error = "Could not extract readable text from PDF (check pdftotext / tesseract / Vision LLM).";
        return doc;
    }
    doc.ok = true;
    return doc;
}

} // namespace

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString canonicalizeUrl(const QString &url) {
    QUrl u(url.trimmed());
    if (u.scheme().isEmpty())
        u.setScheme("https");
    u.setScheme(u.scheme().toLower());
    u.setHost(u.host().toLower());
    QString path = u.path();
    while (path.size() > 1 && path.endsWith('/'))
        path.chop(1);
    if (path.isEmpty())
        path = "/";
    u.setPath(path);
    u.setFragment(QString());
    return u.toString();
}

bool isSupportedExtension(const QString &filePath) {
    const QString ext = QFileInfo(filePath).suffix().toLower();
    return ext == "pdf" || ext == "epub" || ext == "html" || ext == "htm" || ext == "md" || ext == "markdown";
}

ExtractedDocument extractEpub(const QByteArray &rawBytes, const QString &sourceRef, const QString &sourceFilename) {
    ExtractedDocument doc;
    doc.sourceType = "epub";
    doc.sourceRef = sourceRef;
    doc.rawBytes = rawBytes;
    doc.contentHash = sha256Hex(rawBytes);
    doc.sourceFilename = sourceFilename;

    if (QStandardPaths::findExecutable("unzip").isEmpty()) {
        doc.error = "Cannot extract EPUB: 'unzip' command is not installed.";
        return doc;
    }

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        doc.error = "Failed to create temporary directory for EPUB extraction.";
        return doc;
    }
    const QString epubPath = tmpDir.filePath("book.epub");
    QFile f(epubPath);
    if (!f.open(QIODevice::WriteOnly)) {
        doc.error = "Failed to stage EPUB file.";
        return doc;
    }
    f.write(rawBytes);
    f.close();

    const QString extractDir = tmpDir.filePath("unpacked");
    QDir().mkpath(extractDir);
    int unzipCode = 0;
    runProcessStdout("unzip", {"-qq", "-o", epubPath, "-d", extractDir}, 30000, &unzipCode);
    if (unzipCode != 0 && unzipCode != 1) {
        doc.error = "Failed to unpack EPUB archive (invalid or corrupted ZIP).";
        return doc;
    }

    // Detect DRM encryption clearly instead of silently producing garbled text
    QFile encFile(extractDir + "/META-INF/encryption.xml");
    if (encFile.open(QIODevice::ReadOnly)) {
        const QString encXml = QString::fromUtf8(encFile.readAll());
        if (encXml.contains("EncryptedData") && !encXml.contains("http://www.idpf.org/2008/embedding")) {
            doc.error = "This EPUB appears to be DRM-protected (META-INF/encryption.xml found). Only DRM-free EPUBs are supported.";
            return doc;
        }
    }

    // 1. Locate OPF package path from META-INF/container.xml
    QString opfRelPath;
    QFile containerFile(extractDir + "/META-INF/container.xml");
    if (containerFile.open(QIODevice::ReadOnly)) {
        QXmlStreamReader xml(&containerFile);
        while (!xml.atEnd()) {
            xml.readNext();
            if (xml.isStartElement() && xml.name().toString() == "rootfile") {
                opfRelPath = xml.attributes().value("full-path").toString();
                if (!opfRelPath.isEmpty())
                    break;
            }
        }
    }
    if (opfRelPath.isEmpty()) {
        doc.error = "Invalid EPUB: missing META-INF/container.xml rootfile.";
        return doc;
    }

    const QString opfPath = extractDir + "/" + opfRelPath;
    const QString opfDir = QFileInfo(opfPath).absolutePath();
    QFile opfFile(opfPath);
    if (!opfFile.open(QIODevice::ReadOnly)) {
        doc.error = "Invalid EPUB: could not open OPF package file.";
        return doc;
    }

    // 2. Parse OPF metadata, manifest, cover reference, and reading-order spine
    struct ManifestItem { QString href; QString mediaType; QString properties; };
    QHash<QString, ManifestItem> manifest;
    QStringList spineIds;
    QString coverMetaId;

    QXmlStreamReader opf(&opfFile);
    while (!opf.atEnd()) {
        opf.readNext();
        if (!opf.isStartElement())
            continue;
        const QString name = opf.name().toString();
        if (name == "title" && doc.suggestedTitle.isEmpty()) {
            doc.suggestedTitle = opf.readElementText().trimmed();
        } else if (name == "creator" && doc.suggestedAuthor.isEmpty()) {
            doc.suggestedAuthor = opf.readElementText().trimmed();
        } else if (name == "date" && doc.suggestedDate.isEmpty()) {
            const QString rawDate = opf.readElementText().trimmed();
            const auto m = QRegularExpression("\\d{4}-\\d{2}-\\d{2}|\\d{4}").match(rawDate);
            if (m.hasMatch()) doc.suggestedDate = m.captured(0);
        } else if (name == "meta") {
            if (opf.attributes().value("name").toString() == "cover")
                coverMetaId = opf.attributes().value("content").toString();
        } else if (name == "item") {
            const QString id = opf.attributes().value("id").toString();
            const QString href = QUrl::fromPercentEncoding(opf.attributes().value("href").toString().toUtf8());
            const QString mediaType = opf.attributes().value("media-type").toString();
            const QString props = opf.attributes().value("properties").toString();
            manifest.insert(id, {href, mediaType, props});
        } else if (name == "itemref") {
            const QString idref = opf.attributes().value("idref").toString();
            if (!idref.isEmpty())
                spineIds.append(idref);
        }
    }

    if (doc.suggestedTitle.isEmpty())
        doc.suggestedTitle = niceTitleFromFilename(sourceFilename);

    // 3. Find cover image in manifest
    QString coverHref;
    if (!coverMetaId.isEmpty() && manifest.contains(coverMetaId)
        && manifest[coverMetaId].mediaType.startsWith("image/")) {
        coverHref = manifest[coverMetaId].href;
    }
    if (coverHref.isEmpty()) {
        for (auto it = manifest.cbegin(); it != manifest.cend(); ++it) {
            if (it->properties.contains("cover-image") && it->mediaType.startsWith("image/")) {
                coverHref = it->href;
                break;
            }
        }
    }
    if (coverHref.isEmpty()) {
        for (auto it = manifest.cbegin(); it != manifest.cend(); ++it) {
            if (it->mediaType.startsWith("image/") && it.key().toLower().contains("cover")) {
                coverHref = it->href;
                break;
            }
        }
    }
    if (!coverHref.isEmpty()) {
        QFile cf(opfDir + "/" + coverHref);
        if (cf.open(QIODevice::ReadOnly))
            doc.coverBytes = cf.readAll();
    }

    // 4. Convert spine XHTML chapters to Markdown
    QStringList chapters;
    int chapterCount = 0;
    for (const QString &idref : spineIds) {
        if (!manifest.contains(idref))
            continue;
        const ManifestItem &item = manifest[idref];
        if (!item.mediaType.contains("html") && !item.mediaType.contains("xml"))
            continue;
        QFile chFile(opfDir + "/" + item.href);
        if (!chFile.open(QIODevice::ReadOnly))
            continue;
        const QString xhtml = QString::fromUtf8(chFile.readAll());
        QString bodyHtml = xhtml;
        const auto bodyMatch = QRegularExpression("<body[^>]*>(.*)</body>",
                                                  QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption)
                                   .match(xhtml);
        if (bodyMatch.hasMatch())
            bodyHtml = bodyMatch.captured(1);

        const QString md = htmlFragmentToMarkdown(bodyHtml);
        if (md.size() >= 15) {
            ++chapterCount;
            chapters << md;
        }
    }

    doc.totalPages = qMax(1, chapterCount);
    doc.markdownBody = chapters.join("\n\n---\n\n").trimmed();
    if (doc.markdownBody.isEmpty()) {
        doc.error = "EPUB contained no readable XHTML chapters.";
        return doc;
    }
    doc.ok = true;
    return doc;
}

ExtractedDocument extractHtml(const QByteArray &rawBytes, const QString &sourceRef,
                              const QString &sourceFilename, const QString &baseUrl,
                              bool discoverLinks) {
    ExtractedDocument doc;
    doc.sourceType = "html";
    doc.sourceRef = sourceRef;
    doc.rawBytes = rawBytes;
    doc.contentHash = sha256Hex(rawBytes);
    doc.sourceFilename = sourceFilename;
    if (!baseUrl.isEmpty())
        doc.canonicalUrl = canonicalizeUrl(baseUrl);

    const QString html = QString::fromUtf8(rawBytes);

    auto metaContent = [&](const QString &pattern) -> QString {
        const auto m = QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption).match(html);
        return m.hasMatch() ? decodeHtmlEntities(m.captured(1)).trimmed() : QString();
    };

    doc.suggestedTitle = metaContent("<meta[^>]*property=[\"']og:title[\"'][^>]*content=[\"']([^\"']+)[\"']");
    if (doc.suggestedTitle.isEmpty())
        doc.suggestedTitle = metaContent("<title[^>]*>(.*?)</title>");
    if (doc.suggestedTitle.isEmpty())
        doc.suggestedTitle = niceTitleFromFilename(sourceFilename);

    doc.suggestedAuthor = metaContent("<meta[^>]*name=[\"']author[\"'][^>]*content=[\"']([^\"']+)[\"']");
    const QString rawDate = metaContent("<meta[^>]*property=[\"']article:published_time[\"'][^>]*content=[\"']([^\"']+)[\"']");
    if (!rawDate.isEmpty()) {
        const auto dm = QRegularExpression("\\d{4}-\\d{2}-\\d{2}|\\d{4}").match(rawDate);
        if (dm.hasMatch()) doc.suggestedDate = dm.captured(0);
    }

    const QString ogImg = metaContent("<meta[^>]*property=[\"']og:image[\"'][^>]*content=[\"']([^\"']+)[\"']");
    if (!ogImg.isEmpty()) {
        doc.coverHintUrl = baseUrl.isEmpty() ? ogImg : QUrl(baseUrl).resolved(QUrl(ogImg)).toString();
    }

    if (discoverLinks && !baseUrl.isEmpty()) {
        const QUrl base(baseUrl);
        const QString baseHost = base.host().toLower();
        QSet<QString> seen;
        seen.insert(doc.canonicalUrl);
        static const QRegularExpression hrefRe("<a\\s+[^>]*href=[\"']([^\"'#]+)[\"']", QRegularExpression::CaseInsensitiveOption);
        auto it = hrefRe.globalMatch(html);
        while (it.hasNext() && doc.extraLinks.size() < 25) {
            const QUrl resolved = base.resolved(QUrl(it.next().captured(1).trimmed()));
            if ((resolved.scheme() == "http" || resolved.scheme() == "https")
                && resolved.host().toLower() == baseHost) {
                const QString canon = canonicalizeUrl(resolved.toString());
                if (!seen.contains(canon)) {
                    seen.insert(canon);
                    doc.extraLinks.append(canon);
                }
            }
        }
    }

    // Prefer <article> or <main> if present
    QString contentHtml = html;
    for (const char *tag : {"article", "main", "body"}) {
        const auto m = QRegularExpression(
            QString("<%1[^>]*>(.*)</%1>").arg(tag),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption)
            .match(html);
        if (m.hasMatch() && m.captured(1).size() > 80) {
            contentHtml = m.captured(1);
            break;
        }
    }

    doc.markdownBody = htmlFragmentToMarkdown(contentHtml);
    doc.ok = !doc.markdownBody.isEmpty();
    if (!doc.ok)
        doc.error = "HTML document produced no readable text.";
    return doc;
}

ExtractedDocument extractMarkdown(const QByteArray &rawBytes, const QString &sourceRef,
                                  const QString &sourceFilename, const QString &canonicalUrl) {
    ExtractedDocument doc;
    doc.sourceType = "markdown";
    doc.sourceRef = sourceRef;
    doc.rawBytes = rawBytes;
    doc.contentHash = sha256Hex(rawBytes);
    doc.sourceFilename = sourceFilename;
    doc.canonicalUrl = canonicalUrl;

    QString text = QString::fromUtf8(rawBytes);
    static const QRegularExpression fmRe("^---\\s*\\n(.*?)\\n---\\s*\\n", QRegularExpression::DotMatchesEverythingOption);
    const auto fmMatch = fmRe.match(text);
    if (fmMatch.hasMatch()) {
        const QString fm = fmMatch.captured(1);
        for (const QString &line : fm.split('\n')) {
            const int colon = line.indexOf(':');
            if (colon <= 0) continue;
            const QString k = line.left(colon).trimmed().toLower();
            QString v = line.mid(colon + 1).trimmed();
            if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\'')))
                v = v.mid(1, v.size() - 2);
            if (k == "title" && doc.suggestedTitle.isEmpty()) doc.suggestedTitle = v;
            else if (k == "author" && doc.suggestedAuthor.isEmpty()) doc.suggestedAuthor = v;
            else if (k == "date" && doc.suggestedDate.isEmpty()) doc.suggestedDate = v;
        }
        text = text.mid(fmMatch.capturedLength()).trimmed();
    }

    if (doc.suggestedTitle.isEmpty()) {
        const auto h1 = QRegularExpression("^#\\s+(.+)$", QRegularExpression::MultilineOption).match(text);
        if (h1.hasMatch())
            doc.suggestedTitle = h1.captured(1).trimmed();
        else
            doc.suggestedTitle = niceTitleFromFilename(sourceFilename);
    }

    // First embedded image for cover hint
    const auto imgMatch = QRegularExpression("!\\[[^\\]]*\\]\\(([^)]+)\\)").match(text);
    if (imgMatch.hasMatch()) {
        const QString target = imgMatch.captured(1).trimmed();
        if (target.startsWith("http://") || target.startsWith("https://")) {
            doc.coverHintUrl = target;
        } else if (QFileInfo::exists(sourceRef)) {
            const QString candidate = QFileInfo(sourceRef).dir().absoluteFilePath(target);
            if (QFileInfo::exists(candidate))
                doc.coverHintPath = candidate;
        }
    }

    doc.markdownBody = text.trimmed();
    doc.ok = !doc.markdownBody.isEmpty();
    if (!doc.ok)
        doc.error = "Markdown file is empty.";
    return doc;
}

ExtractedDocument extractFile(const QString &filePath, const VaultConfig &cfg, const LLMClient *llm) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        ExtractedDocument err;
        err.sourceRef = filePath;
        err.error = "Cannot read file: " + filePath;
        return err;
    }
    const QByteArray bytes = f.readAll();
    const QFileInfo fi(filePath);
    const QString ext = fi.suffix().toLower();
    if (ext == "pdf") return extractPdf(bytes, fi.absoluteFilePath(), fi.fileName(), cfg, llm);
    if (ext == "epub") return extractEpub(bytes, fi.absoluteFilePath(), fi.fileName());
    if (ext == "html" || ext == "htm") return extractHtml(bytes, fi.absoluteFilePath(), fi.fileName());
    if (ext == "md" || ext == "markdown") return extractMarkdown(bytes, fi.absoluteFilePath(), fi.fileName());

    ExtractedDocument err;
    err.sourceRef = filePath;
    err.error = "Unsupported file format: ." + ext;
    return err;
}

ExtractedDocument extractUrl(const QString &url, const VaultConfig &cfg, const LLMClient *llm, bool discoverLinks) {
    QString contentType;
    QString finalUrl;
    QString errStr;
    const QByteArray bytes = fetchHttpBytes(url, &contentType, &finalUrl, &errStr);
    if (bytes.isEmpty()) {
        ExtractedDocument err;
        err.sourceRef = url;
        err.error = errStr.isEmpty() ? "Empty response from URL" : errStr;
        return err;
    }
    const QString canon = canonicalizeUrl(finalUrl.isEmpty() ? url : finalUrl);
    const QUrl parsed(canon);
    QString filename = QFileInfo(parsed.path()).fileName();
    if (filename.isEmpty())
        filename = parsed.host() + ".html";

    if (contentType.contains("application/pdf") || filename.endsWith(".pdf", Qt::CaseInsensitive))
        return extractPdf(bytes, canon, filename, cfg, llm, canon);
    if (contentType.contains("application/epub+zip") || filename.endsWith(".epub", Qt::CaseInsensitive)) {
        ExtractedDocument d = extractEpub(bytes, canon, filename);
        d.canonicalUrl = canon;
        return d;
    }
    if (contentType.contains("text/markdown") || filename.endsWith(".md", Qt::CaseInsensitive))
        return extractMarkdown(bytes, canon, filename, canon);
    return extractHtml(bytes, canon, filename, canon, discoverLinks);
}

bool generateTypographicCover(const QString &destPath, const QString &title,
                              const QString &author, const QString &badge) {
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    QImage img(1200, 675, QImage::Format_RGB32);
    img.fill(QColor(22, 27, 34));

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    p.fillRect(0, 0, 1200, 14, QColor(88, 166, 255));
    p.setPen(QPen(QColor(48, 54, 61), 2));
    p.drawRect(64, 64, 1200 - 128, 675 - 128);

    // Badge pill
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(33, 45, 64));
    p.drawRoundedRect(96, 96, 180, 44, 8, 8);
    p.setPen(QColor(121, 192, 255));
    QFont badgeFont("Sans", 16, QFont::Bold);
    p.setFont(badgeFont);
    p.drawText(QRect(96, 96, 180, 44), Qt::AlignCenter, badge.toUpper());

    // Title
    p.setPen(QColor(240, 246, 252));
    QFont titleFont("Sans", 34, QFont::Bold);
    p.setFont(titleFont);
    p.drawText(QRect(96, 175, 1008, 310), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
               title.trimmed().isEmpty() ? "Untitled Document" : title.trimmed());

    // Author
    if (!author.trimmed().isEmpty() && author.trimmed().toLower() != "unknown") {
        p.setPen(QColor(139, 148, 158));
        QFont authorFont("Sans", 20);
        p.setFont(authorFont);
        p.drawText(QRect(96, 515, 1008, 45), Qt::AlignLeft | Qt::AlignVCenter, "By " + author.trimmed());
    }

    p.setPen(QColor(88, 166, 255));
    QFont footFont("Sans", 16, QFont::Bold);
    p.setFont(footFont);
    p.drawText(QRect(96, 565, 1008, 36), Qt::AlignLeft | Qt::AlignVCenter, "DocVaultOmarchy");

    p.end();
    return img.save(destPath, "PNG");
}

bool createCoverImage(const ExtractedDocument &extracted, const QString &destPath,
                      const QString &title, const QString &author, bool allowBrowserScreenshot) {
    QDir().mkpath(QFileInfo(destPath).absolutePath());

    // 1. Directly extracted cover bytes (PDF page 1 or EPUB cover image)
    if (!extracted.coverBytes.isEmpty()) {
        QImage img;
        if (img.loadFromData(extracted.coverBytes)) {
            if (img.width() > 1400 || img.height() > 1400)
                img = img.scaled(1400, 1400, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            if (img.save(destPath, "PNG"))
                return true;
        }
    }

    // 2. HTML/URL headless Chromium viewport screenshot
    if (extracted.sourceType == "html" && allowBrowserScreenshot) {
        QString chromium = QStandardPaths::findExecutable("chromium");
        if (chromium.isEmpty()) chromium = QStandardPaths::findExecutable("google-chrome");
        if (!chromium.isEmpty()) {
            QString target = extracted.canonicalUrl;
            QTemporaryFile tmpHtml;
            if (target.isEmpty()) {
                tmpHtml.setFileTemplate(QDir::tempPath() + "/docuvault_XXXXXX.html");
                if (tmpHtml.open()) {
                    tmpHtml.write(extracted.rawBytes);
                    tmpHtml.flush();
                    target = QUrl::fromLocalFile(tmpHtml.fileName()).toString();
                }
            }
            if (!target.isEmpty()) {
                int code = 0;
                runProcessStdout(chromium, {
                    "--headless=new", "--disable-gpu", "--no-sandbox",
                    "--hide-scrollbars", "--window-size=1280,800",
                    "--screenshot=" + destPath, target
                }, 20000, &code);
                if (code == 0 && QFileInfo(destPath).size() > 1024)
                    return true;
            }
        }
    }

    // 3. Local or remote cover hint image
    if (!extracted.coverHintPath.isEmpty()) {
        QImage img(extracted.coverHintPath);
        if (!img.isNull()) {
            if (img.width() > 1400 || img.height() > 1400)
                img = img.scaled(1400, 1400, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            if (img.save(destPath, "PNG"))
                return true;
        }
    }
    if (!extracted.coverHintUrl.isEmpty() && extracted.coverHintUrl.startsWith("http")) {
        const QByteArray bytes = fetchHttpBytes(extracted.coverHintUrl);
        QImage img;
        if (!bytes.isEmpty() && img.loadFromData(bytes)) {
            if (img.width() > 1400 || img.height() > 1400)
                img = img.scaled(1400, 1400, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            if (img.save(destPath, "PNG"))
                return true;
        }
    }

    // 4. Clean typographic cover card fallback
    return generateTypographicCover(destPath, title, author, extracted.sourceType.toUpper());
}
