#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "extractors.h"
#include "pdfquality.h"
#include "theme.h"
#include "translator.h"
#include "vaultwriter.h"

#include <QImage>
#include <QProcess>

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class DocuVaultTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void pdfQualityDetectsGarbage() {
        const QString clean = "Hyprland is a dynamic tiling Wayland compositor for Linux and Omarchy with clean configuration files.";
        QVERIFY(assessPageTextQuality(clean, false).isClean);
        QVERIFY(!assessPageTextQuality("  ", true).isClean);
        QVERIFY(!assessPageTextQuality("(cid:12)(cid:45)(cid:88)(cid:19) (cid:72)(cid:101)(cid:108) (cid:99)(cid:100)(cid:101)", false).isClean);
        QVERIFY(!assessPageTextQuality(QString("Normal ") + QString(30, QChar(0xFFFD)), false).isClean);
        QVERIFY(!assessPageTextQuality("T h i s  i s  a  b r o k e n  P D F  w i t h  s p a c e d  l e t t e r s  e v e r y w h e r e", false).isClean);
    }

    void epubAndPipelineEndToEnd() {
        QTemporaryDir dir;
        const QString incoming = dir.filePath("incoming");
        QVERIFY(QDir().mkpath(incoming));

        // Build a real DRM-free EPUB archive (ZIP) with cover image + 2 XHTML chapters
        const QString epubSrc = dir.filePath("epub_src");
        QVERIFY(QDir().mkpath(epubSrc + "/META-INF"));
        QVERIFY(QDir().mkpath(epubSrc + "/OEBPS"));
        QVERIFY(write(epubSrc + "/mimetype", "application/epub+zip"));
        QVERIFY(write(epubSrc + "/META-INF/container.xml",
                      "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>"));
        QVERIFY(write(epubSrc + "/OEBPS/content.opf",
                      "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>Linux Handbook</dc:title><dc:creator>Ada Lovelace</dc:creator><dc:date>2026-02-01</dc:date><meta name=\"cover\" content=\"cover-img\"/></metadata><manifest><item id=\"cover-img\" href=\"cover.png\" media-type=\"image/png\" properties=\"cover-image\"/><item id=\"ch1\" href=\"ch1.xhtml\" media-type=\"application/xhtml+xml\"/><item id=\"ch2\" href=\"ch2.xhtml\" media-type=\"application/xhtml+xml\"/></manifest><spine><itemref idref=\"ch1\"/><itemref idref=\"ch2\"/></spine></package>"));
        QImage cover(200, 300, QImage::Format_RGB32);
        cover.fill(QColor(40, 80, 140));
        QVERIFY(cover.save(epubSrc + "/OEBPS/cover.png", "PNG"));
        QVERIFY(write(epubSrc + "/OEBPS/ch1.xhtml",
                      "<html><body><h1>Chapter One</h1><p>Hyprland and Wayland run smoothly on Omarchy Linux.</p></body></html>"));
        QVERIFY(write(epubSrc + "/OEBPS/ch2.xhtml",
                      "<html><body><h2>Chapter Two</h2><p>Obsidian vaults organize Markdown books and wikilinks cleanly.</p></body></html>"));

        const QString epubPath = incoming + "/linux_handbook.epub";
        {
            QProcess zip;
            zip.setWorkingDirectory(epubSrc);
            zip.start("python3", {"-c",
                "import zipfile, os, sys\n"
                "with zipfile.ZipFile(sys.argv[1], 'w') as z:\n"
                "  for root, _, files in os.walk('.'):\n"
                "    for f in files:\n"
                "      p = os.path.join(root, f)\n"
                "      z.write(p, os.path.relpath(p, '.'))\n",
                epubPath});
            QVERIFY(zip.waitForFinished(10000));
            QCOMPARE(zip.exitCode(), 0);
        }

        // Add a Markdown doc and an HTML doc to verify multi-format linking
        QVERIFY(write(incoming + "/obsidian_notes.md",
                      "---\ntitle: Obsidian Graph Notes\nauthor: Patrik\n---\n# Obsidian Graph Notes\n\n## Linking\nUse Topic Maps and wikilinks for Linux and Wayland docs.\n\n## Search\nHybrid FTS5 and vector search.\n"));
        QVERIFY(write(incoming + "/omarchy.html",
                      "<!doctype html><html><head><title>Omarchy Desktop</title><meta name=\"author\" content=\"DHH\"/></head><body><article><h1>Omarchy Desktop</h1><h2>Tiling</h2><p>Omarchy Linux runs Hyprland with clean defaults.</p></article></body></html>"));

        // Mock LLM that runs completely offline
        struct StubLLM : LLMClient {
            explicit StubLLM(const VaultConfig &c) : LLMClient(c) {}
            QPair<bool, QString> healthCheck() const override { return {true, "Stub-Qwen3-VL-8B"}; }
            DocumentMetadata analyzeDocument(const QString &md, const QStringList &, const QString &title,
                                             const QString &author, const QString &date, const QString &) const override {
                DocumentMetadata m;
                m.title = title;
                m.author = author.isEmpty() ? "Unknown" : author;
                m.date = date;
                m.summary = "Summary of " + title;
                if (md.toLower().contains("linux")) m.tags << "linux";
                if (md.toLower().contains("obsidian")) m.tags << "obsidian";
                if (m.tags.isEmpty()) m.tags << "reference";
                return m;
            }
            QString answerQuestion(const QString &, const QVector<QPair<StoredDocument, QString>> &ex) const override {
                return ex.isEmpty() ? QString("None") : QString("Grounded in [[%1]]").arg(ex.first().first.slug);
            }
        };

        VaultConfig cfg;
        cfg.vaultPath = dir.filePath("Vault");
        cfg.minRelatedScore = 0.05;
        auto llm = std::make_shared<StubLLM>(cfg);
        Backend backend(cfg, llm, /*allowBrowserScreenshot=*/false);

        const auto results = backend.ingestTargetSync(incoming);
        QCOMPARE(results.size(), 3);
        for (const auto &r : results)
            QCOMPARE(r.status, QString("ingested"));

        // Verify vault outputs: Index.md, DocVault.base, Topic MOCs, cover PNGs, archived sources
        QVERIFY(QFileInfo::exists(cfg.indexMdPath()));
        QVERIFY(QFileInfo::exists(cfg.baseFilePath()));
        QVERIFY(QFileInfo::exists(cfg.topicsDir() + "/linux.md"));
        QVERIFY(QFileInfo::exists(cfg.coversDir() + "/linux-handbook.png"));
        QVERIFY(QFileInfo::exists(cfg.sourcesDir() + "/linux-handbook.epub"));

        QFile epubNote(cfg.documentsDir() + "/linux-handbook.md");
        QVERIFY(epubNote.open(QIODevice::ReadOnly));
        const QString noteText = QString::fromUtf8(epubNote.readAll());
        QVERIFY(noteText.contains("![[assets/covers/linux-handbook.png|640]]"));
        QVERIFY(noteText.contains("Chapter One"));
        QVERIFY(noteText.contains("## Related Documents"));

        // Exact duplicate check
        const auto repeat = backend.ingestTargetSync(incoming);
        for (const auto &r : repeat)
            QCOMPARE(r.status, QString("skipped_exact"));

        // Hybrid search + Ask Q&A
        const auto hits = backend.searchSync("Hyprland Wayland");
        QVERIFY(!hits.isEmpty());
        const QString ans = backend.askSync("What runs on Omarchy Linux?");
        QVERIFY(ans.contains("[["));
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        VaultConfig cfg;
        cfg.vaultPath = dir.filePath("test_vault");
        Backend backend(cfg, nullptr, false);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // The highlighted Folder button caption reads on the accent.
        auto *button = item(window->contentItem(), "folderButton");
        QVERIFY(button);
        QCOMPARE(button->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        // Help overlay opens on ? and closes on Escape.
        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // Settings dialog opens on S and closes on Escape.
        auto *settings = window->findChild<QObject *>("settingsDialog");
        QVERIFY(settings);
        QTest::keyClick(window, 'S');
        QTRY_VERIFY(settings->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settings->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(DocuVaultTests)
#include "docuvault_tests.moc"
