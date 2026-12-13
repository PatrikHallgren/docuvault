#pragma once

#include <QObject>
#include <QString>
#include <QVariantMap>

// Native file/folder picker using org.freedesktop.portal.FileChooser over D-Bus,
// avoiding non-native Qt dialogs on Wayland/Omarchy.
class PortalFilePicker : public QObject {
    Q_OBJECT
public:
    explicit PortalFilePicker(QObject *parent = nullptr);

    void pickFolder(const QString &title);
    void pickFile(const QString &title);

signals:
    void pathPicked(const QString &path, bool isFolder);
    void cancelled();
    void failed(const QString &error);

private slots:
    void onPortalResponse(uint response, const QVariantMap &results);

private:
    void startRequest(const QString &title, bool directory);
    QString m_activeHandle;
    bool m_isFolder = false;
};
