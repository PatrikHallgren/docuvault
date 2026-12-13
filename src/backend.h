#pragma once

#include "llmclient.h"
#include "portalfilepicker.h"
#include "vaultconfig.h"
#include "vaultdb.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <memory>

struct IngestResult {
    QString source;
    QString status; // "ingested", "updated", "skipped_exact", "flagged_near_duplicate", "error"
    QString message;
    StoredDocument doc;
};

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList documents READ documents NOTIFY documentsChanged)
    Q_PROPERTY(QStringList tags READ tags NOTIFY tagsChanged)
    Q_PROPERTY(QString activeTag READ activeTag WRITE setActiveTag NOTIFY activeTagChanged)
    Q_PROPERTY(QVariantList searchResults READ searchResults NOTIFY searchResultsChanged)
    Q_PROPERTY(QString qaAnswer READ qaAnswer NOTIFY qaAnswerChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusMessageChanged)
    Q_PROPERTY(bool llmConnected READ llmConnected NOTIFY llmStatusChanged)
    Q_PROPERTY(QString llmStatusText READ llmStatusText NOTIFY llmStatusChanged)
    Q_PROPERTY(int documentCount READ documentCount NOTIFY statsChanged)
    Q_PROPERTY(int topicCount READ topicCount NOTIFY statsChanged)
    Q_PROPERTY(int chunkCount READ chunkCount NOTIFY statsChanged)
    Q_PROPERTY(QString vaultPath READ vaultPath NOTIFY configChanged)
    Q_PROPERTY(QString llmBaseUrl READ llmBaseUrl NOTIFY configChanged)
    Q_PROPERTY(QString llmApiKey READ llmApiKey NOTIFY configChanged)
    Q_PROPERTY(QString llmModel READ llmModel NOTIFY configChanged)
    Q_PROPERTY(QString ocrEngine READ ocrEngine NOTIFY configChanged)

public:
    explicit Backend(const QString &configPath = QString(), QObject *parent = nullptr);
    explicit Backend(const VaultConfig &cfg, std::shared_ptr<LLMClient> customLlm = nullptr,
                     bool allowBrowserScreenshot = true, QObject *parent = nullptr);

    QVariantList documents() const { return m_documents; }
    QStringList tags() const { return m_tags; }
    QString activeTag() const { return m_activeTag; }
    void setActiveTag(const QString &tag);
    QVariantList searchResults() const { return m_searchResults; }
    QString qaAnswer() const { return m_qaAnswer; }
    bool busy() const { return m_busy; }
    QString statusMessage() const { return m_statusMessage; }
    bool llmConnected() const { return m_llmConnected; }
    QString llmStatusText() const { return m_llmStatusText; }
    int documentCount() const { return m_stats.documents; }
    int topicCount() const { return m_stats.tags; }
    int chunkCount() const { return m_stats.chunks; }

    QString vaultPath() const { return m_cfg.vaultPath; }
    QString llmBaseUrl() const { return m_cfg.llmBaseUrl; }
    QString llmApiKey() const { return m_cfg.llmApiKey; }
    QString llmModel() const { return m_cfg.llmModel; }
    QString ocrEngine() const { return m_cfg.ocrEngine; }

    // Synchronous APIs for unit tests and headless CLI subcommands
    QVector<IngestResult> ingestTargetSync(const QString &target, bool force = false,
                                           bool allowNearDuplicate = false, bool crawlLinks = false);
    QVector<SearchHit> searchSync(const QString &query, int limit = 12, const QString &tag = QString());
    QString askSync(const QString &question, int limit = 6);
    QPair<int, int> rebuildSync();
    void refreshFromDisk();

    // Asynchronous QML-invokable actions
    Q_INVOKABLE void pickFolderToIngest();
    Q_INVOKABLE void pickFileToIngest();
    Q_INVOKABLE void ingestTarget(const QString &target, bool force = false, bool crawlLinks = false);
    Q_INVOKABLE void search(const QString &query);
    Q_INVOKABLE void askVault(const QString &question);
    Q_INVOKABLE void rebuildVault();
    Q_INVOKABLE void checkLlmHealth();
    Q_INVOKABLE void openNoteInObsidian(const QString &noteRelpath);
    Q_INVOKABLE void openVaultFolder();
    Q_INVOKABLE void saveSettings(const QString &vaultPath, const QString &llmBaseUrl,
                                  const QString &llmApiKey, const QString &llmModel,
                                  const QString &ocrEngine);

signals:
    void documentsChanged();
    void tagsChanged();
    void activeTagChanged();
    void searchResultsChanged();
    void qaAnswerChanged();
    void busyChanged();
    void statusMessageChanged();
    void llmStatusChanged();
    void statsChanged();
    void configChanged();

private:
    IngestResult ingestSingleExtracted(const struct ExtractedDocument &extracted, VaultDB &db,
                                       const LLMClient &llm, bool force, bool allowNearDuplicate);
    void setBusy(bool b);
    void setStatus(const QString &msg);

    VaultConfig m_cfg;
    QString m_configPath;
    std::shared_ptr<LLMClient> m_customLlm;
    bool m_allowBrowserScreenshot = true;
    PortalFilePicker m_picker;

    QVariantList m_documents;
    QStringList m_tags;
    QString m_activeTag;
    QVariantList m_searchResults;
    QString m_qaAnswer;
    bool m_busy = false;
    QString m_statusMessage;
    bool m_llmConnected = false;
    QString m_llmStatusText;
    VaultStats m_stats;
};
