#pragma once

#include "vaultconfig.h"
#include "vaultdb.h"

#include <QPair>
#include <QString>
#include <QVector>

QString slugifyTitle(const QString &text, int maxLen = 80);
void ensureVaultStructure(const VaultConfig &cfg);
QString buildIntraFileToc(const QString &markdownBody);
bool writeDocumentNote(const VaultConfig &cfg, const StoredDocument &doc,
                       const QString &markdownBody,
                       const QVector<QPair<StoredDocument, double>> &related = {});
bool updateNoteRelatedLinks(const VaultConfig &cfg, const StoredDocument &doc,
                            const QVector<QPair<StoredDocument, double>> &related);
int rebuildTopicMocs(const VaultConfig &cfg, const QVector<StoredDocument> &docs);
bool rebuildMasterIndex(const VaultConfig &cfg, const QVector<StoredDocument> &docs);
bool writeObsidianBase(const VaultConfig &cfg);
QPair<int, int> rebuildVaultGraphAndIndex(const VaultConfig &cfg, const VaultDB &db);
