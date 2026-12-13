#pragma once

#include <QDir>
#include <QString>

struct VaultConfig {
    QString vaultPath = QDir::homePath() + "/Documents/DocVaultOmarchy";
    bool archiveSources = true;

    QString llmBaseUrl = "http://localhost:8899/v1";
    QString llmApiKey = "";
    QString llmModel = "unsloth/Qwen3-VL-8B-Instruct-GGUF";
    QString llmVisionModel = "";
    int llmTimeoutSeconds = 120;
    int llmMaxContextChars = 14000;

    QString ocrEngine = "auto"; // "auto", "vision_llm", "tesseract"
    int ocrMaxImageDim = 1500;
    double ocrMinQualityScore = 0.60;

    double nearDuplicateThreshold = 0.90;
    int maxRelatedDocs = 5;
    double minRelatedScore = 0.35;

    QString effectiveVisionModel() const {
        return llmVisionModel.trimmed().isEmpty() ? llmModel : llmVisionModel.trimmed();
    }

    QString documentsDir() const { return vaultPath + "/documents"; }
    QString coversDir() const { return vaultPath + "/assets/covers"; }
    QString sourcesDir() const { return vaultPath + "/sources"; }
    QString topicsDir() const { return vaultPath + "/topics"; }
    QString dbPath() const { return vaultPath + "/.docvault/index.db"; }
    QString indexMdPath() const { return vaultPath + "/Index.md"; }
    QString baseFilePath() const { return vaultPath + "/DocVault.base"; }

    static QString defaultConfigFilePath();
    static VaultConfig load(const QString &filePath = QString());
    bool save(const QString &filePath = QString()) const;
};
