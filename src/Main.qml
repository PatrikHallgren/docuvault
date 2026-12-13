import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1120
    height: 740
    minimumWidth: 760
    minimumHeight: 520
    visible: true
    title: "DocuVault"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    // Mode 0: Document detail view, Mode 1: Hybrid Search & Ask LLM
    property int mode: 0
    readonly property bool typing: urlDialog.opened || settingsDialog.opened || help.opened || searchField.activeFocus
    readonly property var currentDoc: (docList.currentIndex >= 0 && docList.currentIndex < backend.documents.length)
                                      ? backend.documents[docList.currentIndex]
                                      : null

    Shortcut { sequence: "F"; enabled: !win.typing; onActivated: backend.pickFolderToIngest() }
    Shortcut { sequence: "I"; enabled: !win.typing; onActivated: backend.pickFileToIngest() }
    Shortcut { sequence: "U"; enabled: !win.typing; onActivated: urlDialog.open() }
    Shortcut { sequence: "/"; enabled: !win.typing; onActivated: { win.mode = 1; searchField.forceActiveFocus() } }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.rebuildVault() }
    Shortcut { sequence: "S"; enabled: !win.typing; onActivated: settingsDialog.open() }
    Shortcut { sequence: "Up"; enabled: !win.typing && win.mode === 0; onActivated: docList.decrementCurrentIndex() }
    Shortcut { sequence: "Down"; enabled: !win.typing && win.mode === 0; onActivated: docList.incrementCurrentIndex() }
    Shortcut { sequence: "Escape"; enabled: !urlDialog.opened && !settingsDialog.opened && !help.opened; onActivated: { win.mode = 0; searchField.focus = false } }
    Shortcut { sequence: "?"; enabled: !urlDialog.opened && !settingsDialog.opened && !searchField.activeFocus; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Top bar
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 56
                color: theme.colors.lighter_background || theme.background

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    spacing: 10

                    Label {
                        text: "DocuVault"
                        font.pixelSize: 18
                        font.bold: true
                        color: theme.foreground
                    }

                    Rectangle {
                        Layout.preferredHeight: 24
                        Layout.preferredWidth: statsLabel.implicitWidth + 16
                        radius: Math.min(4, theme.radius)
                        color: theme.colors.selection || theme.background
                        Label {
                            id: statsLabel
                            anchors.centerIn: parent
                            font.pixelSize: 12
                            text: qsTr("%1 docs · %2 topics")
                                      .arg(backend.documentCount.toLocaleString(Qt.locale(), "f", 0))
                                      .arg(backend.topicCount.toLocaleString(Qt.locale(), "f", 0))
                            color: theme.foreground
                        }
                    }

                    Rectangle {
                        Layout.preferredHeight: 24
                        Layout.preferredWidth: llmLabel.implicitWidth + 16
                        radius: Math.min(4, theme.radius)
                        color: "transparent"
                        border.color: backend.llmConnected ? (theme.colors.green || theme.accent)
                                                           : (theme.colors.yellow || theme.colors.muted || theme.foreground)
                        border.width: 1
                        Label {
                            id: llmLabel
                            anchors.centerIn: parent
                            font.pixelSize: 12
                            text: backend.llmConnected ? qsTr("LLM Ready") : qsTr("LLM Offline")
                            color: backend.llmConnected ? (theme.colors.green || theme.accent)
                                                        : (theme.colors.yellow || theme.foreground)
                        }
                    }

                    Item { Layout.fillWidth: true }

                    Button {
                        id: folderBtn
                        objectName: "folderButton"
                        text: qsTr("Folder")
                        highlighted: true
                        Material.roundedScale: theme.radius
                        enabled: !backend.busy
                        onClicked: backend.pickFolderToIngest()
                        background: Rectangle {
                            implicitWidth: 76
                            implicitHeight: 34
                            radius: Math.min(6, theme.radius)
                            color: folderBtn.down ? Qt.darker(theme.accent, 1.15) : theme.accent
                        }
                        contentItem: Label {
                            text: folderBtn.text
                            color: theme.accentForeground
                            font.bold: true
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }

                    Button {
                        objectName: "fileButton"
                        text: qsTr("File")
                        flat: true
                        Material.roundedScale: theme.radius
                        enabled: !backend.busy
                        onClicked: backend.pickFileToIngest()
                    }

                    Button {
                        objectName: "urlButton"
                        text: qsTr("URL")
                        flat: true
                        Material.roundedScale: theme.radius
                        enabled: !backend.busy
                        onClicked: urlDialog.open()
                    }

                    Button {
                        objectName: "searchModeButton"
                        text: win.mode === 1 ? qsTr("Library") : qsTr("Search")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: {
                            win.mode = win.mode === 1 ? 0 : 1
                            if (win.mode === 1)
                                searchField.forceActiveFocus()
                        }
                    }

                    Button {
                        objectName: "settingsButton"
                        text: qsTr("Settings")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: settingsDialog.open()
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: theme.colors.selection || theme.foreground
                opacity: 0.35
            }

            // Main two-pane area
            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // Left sidebar: tags + document list
                Rectangle {
                    Layout.preferredWidth: 320
                    Layout.fillHeight: true
                    color: theme.colors.lighter_background || theme.background

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        // Tag filter bar
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6

                            Rectangle {
                                width: allTagLabel.implicitWidth + 14
                                height: 24
                                radius: Math.min(4, theme.radius)
                                color: backend.activeTag === "" ? theme.accent : "transparent"
                                border.color: theme.colors.selection || theme.foreground
                                border.width: backend.activeTag === "" ? 0 : 1
                                Label {
                                    id: allTagLabel
                                    anchors.centerIn: parent
                                    font.pixelSize: 12
                                    text: qsTr("All")
                                    color: backend.activeTag === "" ? theme.accentForeground : theme.foreground
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: backend.activeTag = ""
                                }
                            }

                            Repeater {
                                model: backend.tags.slice(0, 12)
                                delegate: Rectangle {
                                    required property string modelData
                                    width: tagChipLabel.implicitWidth + 14
                                    height: 24
                                    radius: Math.min(4, theme.radius)
                                    color: backend.activeTag === modelData ? theme.accent : "transparent"
                                    border.color: theme.colors.selection || theme.foreground
                                    border.width: backend.activeTag === modelData ? 0 : 1
                                    Label {
                                        id: tagChipLabel
                                        anchors.centerIn: parent
                                        font.pixelSize: 12
                                        text: "#" + modelData
                                        color: backend.activeTag === modelData ? theme.accentForeground : theme.foreground
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: backend.activeTag = (backend.activeTag === modelData ? "" : modelData)
                                    }
                                }
                            }
                        }

                        // Document list
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true

                            ListView {
                                id: docList
                                objectName: "docList"
                                anchors.fill: parent
                                clip: true
                                model: backend.documents
                                spacing: 4
                                delegate: Rectangle {
                                    required property int index
                                    required property var modelData
                                    width: ListView.view.width
                                    height: 62
                                    radius: Math.min(4, theme.radius)
                                    color: ListView.isCurrentItem ? (theme.colors.selection || theme.background) : "transparent"

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.margins: 8
                                        spacing: 10

                                        Rectangle {
                                            Layout.preferredWidth: 36
                                            Layout.preferredHeight: 46
                                            radius: Math.min(3, theme.radius)
                                            color: theme.background
                                            clip: true
                                            Image {
                                                anchors.fill: parent
                                                source: modelData.coverUrl || ""
                                                fillMode: Image.PreserveAspectCrop
                                                asynchronous: true
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2
                                            Label {
                                                Layout.fillWidth: true
                                                text: modelData.title
                                                font.pixelSize: 13
                                                font.bold: true
                                                elide: Text.ElideRight
                                            }
                                            Label {
                                                Layout.fillWidth: true
                                                text: modelData.author + " · " + modelData.sourceType
                                                font.pixelSize: 11
                                                color: theme.colors.muted || theme.foreground
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }

                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: {
                                            docList.currentIndex = index
                                            win.mode = 0
                                        }
                                    }
                                }
                            }

                            Label {
                                anchors.centerIn: parent
                                width: parent.width - 24
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                visible: backend.documents.length === 0
                                text: qsTr("No documents yet. Press F for a folder, I for a file, or U for a URL.")
                                color: theme.colors.muted || theme.foreground
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.fillHeight: true
                    color: theme.colors.selection || theme.foreground
                    opacity: 0.35
                }

                // Right pane: Document Detail (mode 0) or Search & Ask LLM (mode 1)
                StackLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    currentIndex: win.mode

                    // Mode 0: Selected document detail
                    Item {
                        Flickable {
                            anchors.fill: parent
                            anchors.margins: 28
                            contentHeight: detailCol.implicitHeight
                            clip: true

                            ColumnLayout {
                                id: detailCol
                                width: parent.width
                                spacing: 14
                                visible: win.currentDoc !== null

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 20

                                    Rectangle {
                                        Layout.preferredWidth: 220
                                        Layout.preferredHeight: 150
                                        radius: theme.radius
                                        color: theme.colors.lighter_background || theme.background
                                        clip: true
                                        Image {
                                            anchors.fill: parent
                                            source: win.currentDoc ? (win.currentDoc.coverUrl || "") : ""
                                            fillMode: Image.PreserveAspectCrop
                                            asynchronous: true
                                        }
                                    }

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 6

                                        Label {
                                            Layout.fillWidth: true
                                            text: win.currentDoc ? win.currentDoc.title : ""
                                            font.pixelSize: 24
                                            font.bold: true
                                            wrapMode: Text.Wrap
                                        }

                                        Label {
                                            Layout.fillWidth: true
                                            text: win.currentDoc
                                                  ? qsTr("By %1 · %2").arg(win.currentDoc.author).arg(win.currentDoc.sourceType)
                                                  : ""
                                            color: theme.colors.muted || theme.foreground
                                        }

                                        Flow {
                                            Layout.fillWidth: true
                                            spacing: 6
                                            Repeater {
                                                model: win.currentDoc ? win.currentDoc.tags : []
                                                delegate: Rectangle {
                                                    required property string modelData
                                                    width: detailTag.implicitWidth + 14
                                                    height: 24
                                                    radius: Math.min(4, theme.radius)
                                                    color: theme.colors.selection || theme.background
                                                    Label {
                                                        id: detailTag
                                                        anchors.centerIn: parent
                                                        font.pixelSize: 12
                                                        text: "#" + modelData
                                                        color: theme.accent
                                                    }
                                                }
                                            }
                                        }

                                        RowLayout {
                                            spacing: 8
                                            Button {
                                                text: qsTr("Open Note")
                                                Material.roundedScale: theme.radius
                                                onClicked: if (win.currentDoc) backend.openNoteInObsidian(win.currentDoc.noteRelpath)
                                            }
                                            Button {
                                                text: qsTr("Open Vault")
                                                flat: true
                                                Material.roundedScale: theme.radius
                                                onClicked: backend.openVaultFolder()
                                            }
                                            Button {
                                                text: qsTr("Rebuild Links")
                                                flat: true
                                                Material.roundedScale: theme.radius
                                                enabled: !backend.busy
                                                onClicked: backend.rebuildVault()
                                            }
                                        }
                                    }
                                }

                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Summary")
                                    font.pixelSize: 15
                                    font.bold: true
                                    color: theme.accent
                                }

                                Label {
                                    Layout.fillWidth: true
                                    text: win.currentDoc && win.currentDoc.summary !== ""
                                          ? win.currentDoc.summary
                                          : qsTr("No summary extracted.")
                                    wrapMode: Text.Wrap
                                }
                            }

                            ColumnLayout {
                                anchors.centerIn: parent
                                width: Math.min(parent.width, 460)
                                spacing: 10
                                visible: win.currentDoc === null

                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    text: qsTr("DocVaultOmarchy")
                                    font.pixelSize: 26
                                    font.bold: true
                                }
                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.Wrap
                                    color: theme.colors.muted || theme.foreground
                                    text: qsTr("Convert PDFs, DRM-free EPUB eBooks, HTML pages, and Markdown files into a linked, searchable Obsidian vault powered by your local LLM.")
                                }
                            }
                        }
                    }

                    // Mode 1: Hybrid Search & Ask LLM
                    Item {
                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 24
                            spacing: 12

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                TextField {
                                    id: searchField
                                    objectName: "searchField"
                                    Layout.fillWidth: true
                                    placeholderText: qsTr("Search vault or ask a question…")
                                    Material.roundedScale: theme.radius
                                    onAccepted: backend.search(text)
                                }

                                Button {
                                    id: searchActionBtn
                                    text: qsTr("Search")
                                    highlighted: true
                                    Material.roundedScale: theme.radius
                                    onClicked: backend.search(searchField.text)
                                    background: Rectangle {
                                        implicitWidth: 84
                                        implicitHeight: 38
                                        radius: Math.min(6, theme.radius)
                                        color: searchActionBtn.down ? Qt.darker(theme.accent, 1.15) : theme.accent
                                    }
                                    contentItem: Label {
                                        text: searchActionBtn.text
                                        color: theme.accentForeground
                                        font.bold: true
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                }

                                Button {
                                    text: qsTr("Ask LLM")
                                    Material.roundedScale: theme.radius
                                    enabled: !backend.busy
                                    onClicked: backend.askVault(searchField.text)
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: qaText.implicitHeight + 24
                                visible: backend.qaAnswer !== ""
                                radius: theme.radius
                                color: theme.colors.lighter_background || theme.background
                                border.color: theme.accent
                                border.width: 1

                                Label {
                                    id: qaText
                                    anchors.fill: parent
                                    anchors.margins: 12
                                    text: backend.qaAnswer
                                    wrapMode: Text.Wrap
                                }
                            }

                            ListView {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                model: backend.searchResults
                                spacing: 8
                                delegate: Rectangle {
                                    required property var modelData
                                    width: ListView.view.width
                                    height: hitCol.implicitHeight + 20
                                    radius: Math.min(4, theme.radius)
                                    color: theme.colors.lighter_background || theme.background

                                    ColumnLayout {
                                        id: hitCol
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 4

                                        Label {
                                            Layout.fillWidth: true
                                            text: modelData.title + " — " + modelData.author
                                            font.bold: true
                                            elide: Text.ElideRight
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            text: modelData.snippet
                                            wrapMode: Text.Wrap
                                            font.pixelSize: 12
                                            color: theme.colors.muted || theme.foreground
                                        }
                                    }

                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: backend.openNoteInObsidian(modelData.noteRelpath)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Bottom status bar
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 30
                color: theme.colors.lighter_background || theme.background

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 14
                    spacing: 12

                    Label {
                        Layout.fillWidth: true
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: backend.statusMessage !== "" ? backend.statusMessage : backend.vaultPath
                        elide: Text.ElideRight
                    }

                    Label {
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Press ? for shortcuts")
                    }
                }
            }
        }
    }

    // Ingest URL Dialog
    Dialog {
        id: urlDialog
        objectName: "urlDialog"
        width: 480
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Ingest URL")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.foreground
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: { urlField.text = ""; urlField.forceActiveFocus() }
        onAccepted: if (urlField.text.trim() !== "") {
            backend.ingestTarget(urlField.text.trim(), forceCheck.checked, crawlCheck.checked)
        }

        ColumnLayout {
            width: parent.width
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: urlField
                Layout.fillWidth: true
                placeholderText: qsTr("https://example.com/article or PDF/EPUB URL")
                Material.roundedScale: theme.radius
                onAccepted: urlDialog.accept()
            }
            CheckBox {
                id: crawlCheck
                text: qsTr("Shallow crawl links on page")
            }
            CheckBox {
                id: forceCheck
                text: qsTr("Force overwrite if already in vault")
            }
        }
    }

    // Settings Dialog
    Dialog {
        id: settingsDialog
        objectName: "settingsDialog"
        width: 520
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Settings")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.foreground
            radius: theme.radius
        }
        standardButtons: Dialog.Save | Dialog.Cancel
        onOpened: {
            vaultField.text = backend.vaultPath
            baseUrlField.text = backend.llmBaseUrl
            apiKeyField.text = backend.llmApiKey
            modelField.text = backend.llmModel
            vaultField.forceActiveFocus()
        }
        onAccepted: backend.saveSettings(vaultField.text, baseUrlField.text, apiKeyField.text, modelField.text, backend.ocrEngine)

        ColumnLayout {
            width: parent.width
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: vaultField
                Layout.fillWidth: true
                placeholderText: qsTr("Obsidian Vault Path")
                Material.roundedScale: theme.radius
            }
            TextField {
                id: baseUrlField
                Layout.fillWidth: true
                placeholderText: qsTr("Local LLM Base URL (e.g. http://localhost:8899/v1)")
                Material.roundedScale: theme.radius
            }
            TextField {
                id: apiKeyField
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: qsTr("LLM API Key (optional)")
                Material.roundedScale: theme.radius
            }
            TextField {
                id: modelField
                Layout.fillWidth: true
                placeholderText: qsTr("Model ID")
                Material.roundedScale: theme.radius
            }
        }
    }

    // Keyboard Shortcuts Dialog (?)
    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 20
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.foreground
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                text: qsTr("Keyboard Shortcuts")
                font.pixelSize: 16
                font.bold: true
            }
            Label { text: qsTr("F — Ingest folder (PDF, EPUB, HTML, Markdown)") }
            Label { text: qsTr("I — Ingest single file") }
            Label { text: qsTr("U — Ingest URL") }
            Label { text: qsTr("/ — Hybrid search & Ask LLM") }
            Label { text: qsTr("R — Rebuild link tree & Obsidian index") }
            Label { text: qsTr("S — Settings (Vault path, Unsloth URL & API key)") }
            Label { text: qsTr("? — Toggle this help overlay") }
            Label { text: qsTr("Q — Quit") }
        }
    }
}
