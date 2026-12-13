#include "vaultconfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

namespace {

QString expandHome(const QString &path) {
    if (path == "~")
        return QDir::homePath();
    if (path.startsWith("~/"))
        return QDir::homePath() + path.mid(1);
    return path;
}

QString unquoteToml(QString value) {
    value = value.trimmed();
    if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"')
                              || (value.front() == '\'' && value.back() == '\''))) {
        value = value.mid(1, value.size() - 2);
        value.replace("\\\"", "\"");
        value.replace("\\\\", "\\");
    } else {
        const int hash = value.indexOf('#');
        if (hash >= 0)
            value = value.left(hash).trimmed();
    }
    return value;
}

QString escapeToml(QString value) {
    value.replace("\\", "\\\\");
    value.replace("\"", "\\\"");
    return value;
}

} // namespace

QString VaultConfig::defaultConfigFilePath() {
    return QDir::homePath() + "/.config/docuvault/config.toml";
}

VaultConfig VaultConfig::load(const QString &filePath) {
    VaultConfig cfg;
    const QString path = filePath.isEmpty() ? defaultConfigFilePath() : filePath;

    QFile file(path);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&file);
        QString section;
        while (!in.atEnd()) {
            const QString line = in.readLine().trimmed();
            if (line.isEmpty() || line.startsWith('#'))
                continue;
            if (line.startsWith('[') && line.endsWith(']')) {
                section = line.mid(1, line.size() - 2).trimmed();
                continue;
            }
            const int eq = line.indexOf('=');
            if (eq <= 0)
                continue;
            const QString key = line.left(eq).trimmed();
            const QString val = unquoteToml(line.mid(eq + 1));

            if (section == "vault") {
                if (key == "path" && !val.isEmpty()) cfg.vaultPath = expandHome(val);
                else if (key == "archive_sources") cfg.archiveSources = (val == "true");
            } else if (section == "llm") {
                if (key == "base_url" && !val.isEmpty()) cfg.llmBaseUrl = val;
                else if (key == "api_key") cfg.llmApiKey = val;
                else if (key == "model" && !val.isEmpty()) cfg.llmModel = val;
                else if (key == "vision_model") cfg.llmVisionModel = val;
                else if (key == "timeout_seconds") cfg.llmTimeoutSeconds = qMax(10, val.toInt());
                else if (key == "max_context_chars") cfg.llmMaxContextChars = qMax(2000, val.toInt());
            } else if (section == "ocr") {
                if (key == "engine" && !val.isEmpty()) cfg.ocrEngine = val;
                else if (key == "max_image_dim") cfg.ocrMaxImageDim = qBound(512, val.toInt(), 3000);
                else if (key == "min_quality_score") cfg.ocrMinQualityScore = qBound(0.1, val.toDouble(), 0.99);
            } else if (section == "dedup") {
                if (key == "near_duplicate_threshold") cfg.nearDuplicateThreshold = qBound(0.5, val.toDouble(), 0.99);
            } else if (section == "links") {
                if (key == "max_related_docs") cfg.maxRelatedDocs = qBound(1, val.toInt(), 20);
                else if (key == "min_related_score") cfg.minRelatedScore = qBound(0.0, val.toDouble(), 0.95);
            }
        }
    }

    if (const QString envVault = qEnvironmentVariable("DOCVAULT_VAULT_PATH"); !envVault.isEmpty())
        cfg.vaultPath = expandHome(envVault);
    if (const QString envUrl = qEnvironmentVariable("DOCVAULT_LLM_BASE_URL"); !envUrl.isEmpty())
        cfg.llmBaseUrl = envUrl;
    if (const QString envKey = qEnvironmentVariable("DOCVAULT_LLM_API_KEY"); !envKey.isEmpty())
        cfg.llmApiKey = envKey;
    if (const QString envModel = qEnvironmentVariable("DOCVAULT_LLM_MODEL"); !envModel.isEmpty())
        cfg.llmModel = envModel;

    cfg.vaultPath = QDir::cleanPath(expandHome(cfg.vaultPath));
    return cfg;
}

bool VaultConfig::save(const QString &filePath) const {
    const QString path = filePath.isEmpty() ? defaultConfigFilePath() : filePath;
    QDir().mkpath(QFileInfo(path).absolutePath());

    // Atomic save via QSaveFile so a write failure never truncates existing config.
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;

    QTextStream ts(&out);
    ts << "# DocuVault Configuration\n\n";
    ts << "[vault]\n";
    ts << "path = \"" << escapeToml(vaultPath) << "\"\n";
    ts << "archive_sources = " << (archiveSources ? "true" : "false") << "\n\n";
    ts << "[llm]\n";
    ts << "base_url = \"" << escapeToml(llmBaseUrl) << "\"\n";
    ts << "api_key = \"" << escapeToml(llmApiKey) << "\"\n";
    ts << "model = \"" << escapeToml(llmModel) << "\"\n";
    ts << "vision_model = \"" << escapeToml(llmVisionModel) << "\"\n";
    ts << "timeout_seconds = " << llmTimeoutSeconds << "\n";
    ts << "max_context_chars = " << llmMaxContextChars << "\n\n";
    ts << "[ocr]\n";
    ts << "engine = \"" << escapeToml(ocrEngine) << "\"\n";
    ts << "max_image_dim = " << ocrMaxImageDim << "\n";
    ts << "min_quality_score = " << ocrMinQualityScore << "\n\n";
    ts << "[dedup]\n";
    ts << "near_duplicate_threshold = " << nearDuplicateThreshold << "\n\n";
    ts << "[links]\n";
    ts << "max_related_docs = " << maxRelatedDocs << "\n";
    ts << "min_related_score = " << minRelatedScore << "\n";

    return out.commit();
}
