#include "portalfilepicker.h"

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QUrl>
#include <QUuid>

PortalFilePicker::PortalFilePicker(QObject *parent) : QObject(parent) {}

void PortalFilePicker::pickFolder(const QString &title) {
    startRequest(title, true);
}

void PortalFilePicker::pickFile(const QString &title) {
    startRequest(title, false);
}

void PortalFilePicker::startRequest(const QString &title, bool directory) {
    m_isFolder = directory;
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        emit failed(tr("Session D-Bus is not available."));
        return;
    }

    QDBusInterface portal("org.freedesktop.portal.Desktop",
                          "/org/freedesktop/portal/desktop",
                          "org.freedesktop.portal.FileChooser",
                          bus);
    if (!portal.isValid()) {
        emit failed(tr("Desktop file chooser portal is not available."));
        return;
    }

    const QString token = "docuvault_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
    QVariantMap options;
    options.insert("handle_token", token);
    options.insert("directory", directory);
    options.insert("multiple", false);

    QDBusMessage reply = portal.call("OpenFile", QString(), title, options);
    if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty()) {
        emit failed(reply.errorMessage().isEmpty() ? tr("Failed to open file picker.") : reply.errorMessage());
        return;
    }

    const QString handlePath = reply.arguments().constFirst().value<QDBusObjectPath>().path();
    if (!m_activeHandle.isEmpty()) {
        bus.disconnect("org.freedesktop.portal.Desktop", m_activeHandle,
                       "org.freedesktop.portal.Request", "Response",
                       this, SLOT(onPortalResponse(uint,QVariantMap)));
    }
    m_activeHandle = handlePath;
    bus.connect("org.freedesktop.portal.Desktop", m_activeHandle,
                "org.freedesktop.portal.Request", "Response",
                this, SLOT(onPortalResponse(uint,QVariantMap)));
}

void PortalFilePicker::onPortalResponse(uint response, const QVariantMap &results) {
    if (!m_activeHandle.isEmpty()) {
        QDBusConnection::sessionBus().disconnect(
            "org.freedesktop.portal.Desktop", m_activeHandle,
            "org.freedesktop.portal.Request", "Response",
            this, SLOT(onPortalResponse(uint,QVariantMap)));
        m_activeHandle.clear();
    }

    if (response != 0) {
        emit cancelled();
        return;
    }
    const QStringList uris = results.value("uris").toStringList();
    if (uris.isEmpty()) {
        emit cancelled();
        return;
    }
    const QUrl u(uris.first());
    const QString local = u.isLocalFile() ? u.toLocalFile() : uris.first();
    emit pathPicked(local, m_isFolder);
}
