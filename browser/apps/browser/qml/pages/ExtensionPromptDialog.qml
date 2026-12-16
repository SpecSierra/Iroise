/*
 * Iroise: what an extension is allowed to do, asked before it is installed or given more.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

import QtQuick 2.2
import Sailfish.Silica 1.0
import harbour.iroise 1.0

Dialog {
    id: dialog

    property int promptId
    property int kind
    // {"title", "version", "intro", "groups": [{"heading", "lines"}], "notice"}, in the engine's words.
    property var question

    onAccepted: Extensions.answer(promptId, kind, true)
    onRejected: Extensions.answer(promptId, kind, false)

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge

        Column {
            id: column

            width: parent.width
            spacing: Theme.paddingMedium

            DialogHeader {
                //% "Allow"
                acceptText: qsTrId("iroise-he-allow_extension")
            }

            Repeater {
                model: [dialog.question.title, dialog.question.version, dialog.question.intro]

                Label {
                    x: Theme.horizontalPageMargin
                    width: column.width - 2 * x
                    visible: text !== ""
                    wrapMode: Text.WordWrap
                    textFormat: Text.PlainText
                    color: Theme.highlightColor
                    font.pixelSize: index === 0 ? Theme.fontSizeLarge : Theme.fontSizeSmall
                    text: modelData || ""
                }
            }

            Repeater {
                model: dialog.question.groups

                Column {
                    width: column.width

                    SectionHeader {
                        textFormat: Text.PlainText
                        text: modelData.heading
                    }
                    Label {
                        x: Theme.horizontalPageMargin
                        width: parent.width - 2 * x
                        wrapMode: Text.WordWrap
                        textFormat: Text.PlainText
                        font.pixelSize: Theme.fontSizeSmall
                        text: modelData.lines.join("\n")
                    }
                }
            }

            Label {
                x: Theme.horizontalPageMargin
                width: column.width - 2 * x
                visible: text !== ""
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: dialog.question.notice || ""
            }
        }

        VerticalScrollDecorator {}
    }
}
