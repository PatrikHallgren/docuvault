// docuvault — Build and search an Obsidian document vault powered by a local LLM.

#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "theme.h"
#include "translator.h"

namespace {

bool isHeadlessSubcommand(int argc, char *argv[]) {
    if (argc < 2)
        return false;
    const QString cmd = QString::fromLocal8Bit(argv[1]);
    return cmd == "ingest" || cmd == "search" || cmd == "ask" || cmd == "rebuild"
           || cmd == "status" || cmd == "--help" || cmd == "-h" || cmd == "--version";
}

int runCli(int argc, char *argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setApplicationName("docuvault");
    app.setApplicationVersion("0.1.0");

    QTextStream out(stdout);
    QTextStream err(stderr);
    const QStringList args = app.arguments();
    const QString cmd = args.value(1);

    if (cmd == "--version") {
        out << "docuvault " << app.applicationVersion() << "\n";
        return 0;
    }
    if (cmd == "--help" || cmd == "-h") {
        out << "Usage: docuvault [command] [args]\n\n"
            << "Commands (omit to open desktop app):\n"
            << "  ingest <path-or-url> [--force] [--crawl]   Ingest PDF, EPUB, HTML, or Markdown\n"
            << "  search <query>                             Hybrid FTS5 + vector search\n"
            << "  ask <question>                             Ask your local LLM over the vault\n"
            << "  rebuild                                    Rebuild link tree, Topic MOCs, Index.md, DocVault.base\n"
            << "  status                                     Show vault stats and LLM status\n";
        return 0;
    }

    Backend backend;
    if (cmd == "status") {
        LLMClient llm(VaultConfig::load());
        const auto health = llm.healthCheck();
        out << "Vault: " << backend.vaultPath() << "\n"
            << "Documents: " << backend.documentCount()
            << " | Topics: " << backend.topicCount()
            << " | Chunks: " << backend.chunkCount() << "\n"
            << "LLM: " << backend.llmBaseUrl() << " (" << (health.first ? "Connected: " : "Offline: ")
            << health.second << ")\n";
        return 0;
    }
    if (cmd == "rebuild") {
        const auto counts = backend.rebuildSync();
        out << "Rebuilt " << counts.first << " documents and " << counts.second << " topic maps.\n";
        return 0;
    }
    if (cmd == "ingest") {
        if (args.size() < 3) {
            err << "Usage: docuvault ingest <path-or-url> [--force] [--crawl]\n";
            return 1;
        }
        const bool force = args.contains("--force") || args.contains("-f");
        const bool crawl = args.contains("--crawl");
        const auto outcomes = backend.ingestTargetSync(args[2], force, false, crawl);
        bool hadError = false;
        for (const auto &o : outcomes) {
            out << "[" << o.status << "] " << (o.doc.title.isEmpty() ? o.source : o.doc.title)
                << " — " << o.message << "\n";
            if (o.status == "error")
                hadError = true;
        }
        return hadError ? 1 : 0;
    }
    if (cmd == "search") {
        if (args.size() < 3) {
            err << "Usage: docuvault search <query>\n";
            return 1;
        }
        const QString query = args.mid(2).join(' ');
        const auto hits = backend.searchSync(query);
        for (int i = 0; i < hits.size(); ++i) {
            out << (i + 1) << ". " << hits[i].title << " (" << hits[i].author << ") [" << hits[i].noteRelpath << "]\n"
                << "   " << hits[i].snippet << "\n";
        }
        return 0;
    }
    if (cmd == "ask") {
        if (args.size() < 3) {
            err << "Usage: docuvault ask <question>\n";
            return 1;
        }
        out << backend.askSync(args.mid(2).join(' ')) << "\n";
        return 0;
    }
    err << "Unknown command: " << cmd << "\n";
    return 1;
}

} // namespace

int main(int argc, char *argv[]) {
    if (isHeadlessSubcommand(argc, argv))
        return runCli(argc, argv);

    QGuiApplication app(argc, argv);
    app.setApplicationName("docuvault");
    app.setApplicationVersion("0.1.0");
    app.setDesktopFileName("docuvault");
    app.setWindowIcon(QIcon::fromTheme("docuvault", QIcon(":/docuvault.svg")));

    QQuickStyle::setStyle("Material");

    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend;

    const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT");
    if (shot.isEmpty())
        backend.checkLlmHealth();

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    if (!shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
