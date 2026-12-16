/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

// Installed WebExtensions, after Atlantic's page of the same name. The engine installs, checks and runs them.

import QtQuick 2.2
import Sailfish.Silica 1.0
import Sailfish.Pickers 1.0
import harbour.iroise 1.0

Page {
    Component.onCompleted: Extensions.refresh()

    SilicaListView {
        id: list

        anchors.fill: parent
        model: Extensions

        header: PageHeader {
            //% "Extensions"
            title: qsTrId("iroise-la-extensions")
        }

        PullDownMenu {
            MenuItem {
                //% "Install from file"
                text: qsTrId("iroise-me-install_extension")
                onClicked: pageStack.push(filePicker)
            }
        }

        ViewPlaceholder {
            enabled: list.count === 0
            //% "No extensions installed"
            text: qsTrId("iroise-la-no_extensions")
            //% "Pull down to install an .xpi or .zip file"
            hintText: qsTrId("iroise-la-no_extensions_hint")
        }

        delegate: ListItem {
            id: item

            contentHeight: content.height + 2 * Theme.paddingMedium

            function toggle() {
                Extensions.setExtensionEnabled(model.extensionId, !model.extensionEnabled)
            }

            onClicked: toggle()

            menu: ContextMenu {
                MenuItem {
                    text: model.extensionEnabled
                          //% "Disable"
                          ? qsTrId("iroise-me-disable_extension")
                          //% "Enable"
                          : qsTrId("iroise-me-enable_extension")
                    onClicked: item.toggle()
                }
                MenuItem {
                    //% "Remove"
                    text: qsTrId("iroise-me-remove_extension")
                    onClicked: {
                        var id = model.extensionId
                        //% "Removing"
                        item.remorseAction(qsTrId("iroise-la-removing_extension"), function() {
                            Extensions.remove(id)
                        })
                    }
                }
            }

            Row {
                id: content

                x: Theme.horizontalPageMargin
                y: Theme.paddingMedium
                width: parent.width - 2 * Theme.horizontalPageMargin
                spacing: Theme.paddingMedium

                Icon {
                    width: Theme.iconSizeMedium
                    height: width
                    sourceSize.width: width
                    sourceSize.height: height
                    source: Qt.resolvedUrl("../icons/icon-m-extension.svg")
                    opacity: model.extensionEnabled ? 1.0 : 0.4
                }

                Column {
                    width: parent.width - Theme.iconSizeMedium - parent.spacing

                    // NB: What an extension says of itself is shown as plain text, never as markup.
                    Label {
                        width: parent.width
                        truncationMode: TruncationMode.Fade
                        textFormat: Text.PlainText
                        text: model.name
                        color: !model.extensionEnabled ? Theme.secondaryColor
                               : item.highlighted ? Theme.highlightColor : Theme.primaryColor
                    }
                    Label {
                        width: parent.width
                        truncationMode: TruncationMode.Fade
                        textFormat: Text.PlainText
                        font.pixelSize: Theme.fontSizeExtraSmall
                        color: item.highlighted ? Theme.secondaryHighlightColor : Theme.secondaryColor
                        text: model.extensionEnabled
                              ? model.version
                                //% "%1 — disabled"
                              : qsTrId("iroise-la-extension_disabled").arg(model.version)
                    }
                    Label {
                        width: parent.width
                        wrapMode: Text.WordWrap
                        textFormat: Text.PlainText
                        visible: text !== ""
                        font.pixelSize: Theme.fontSizeExtraSmall
                        color: item.highlighted ? Theme.secondaryHighlightColor : Theme.secondaryColor
                        text: model.permissions
                    }
                }
            }
        }

        VerticalScrollDecorator {}
    }

    Component {
        id: filePicker

        FilePickerPage {
            //% "Select an extension"
            title: qsTrId("iroise-ti-pick_extension")
            nameFilters: ["*.xpi", "*.zip"]
            onSelectedContentPropertiesChanged: Extensions.install(selectedContentProperties.filePath)
        }
    }
}
