/****************************************************************************
**
** Copyright (c) 2021 Open Mobile Platform LLC.
**
****************************************************************************/

/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

import QtQuick 2.0
import Sailfish.Silica 1.0
import harbour.iroise 1.0
import "components"

Dialog {
    id: page

    property int uid: -1
    readonly property bool creating: uid < 0
    property LoginModel loginModel
    property SecureAction secureAction
    property alias hostname: hostnameField.text
    property alias username: usernameField.text
    property alias password: passwordField.text

    // The vault locks when the app leaves the foreground, and nothing can be saved into it then.
    canAccept: !loginModel.locked
               && (creating ? (hostname.length > 0 && loginModel.canAdd(hostname, username))
                            : loginModel.canModify(uid, username, password))
    onAcceptBlocked: {
        if (loginModel.locked) {
            unlockField.errorHighlight = true
            unlockField.focus = true
        } else {
            usernameField.errorHighlight = true
        }
    }
    onAccepted: {
        if (creating)
            loginModel.add(hostname, username, password)
        else
            loginModel.modify(uid, username, password)
    }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height

        Column {
            id: column

            width: parent.width

            DialogHeader {
                title: page.creating
                       //% "Add login"
                       ? qsTrId("sailfish_browser-me-login_add_login")
                       //% "Edit login"
                       : qsTrId("sailfish_browser-me-login_edit_login")
            }

            PasswordField {
                id: unlockField

                visible: loginModel.locked
                width: parent.width
                label: qsTrId("sailfish_browser-la-login_master_password")
                EnterKey.iconSource: "image://theme/icon-m-enter-accept"
                EnterKey.onClicked: {
                    if (loginModel.unlock(text)) {
                        text = ""
                        focus = false
                    } else {
                        errorHighlight = true
                    }
                }
                onTextChanged: errorHighlight = false
            }

            TextField {
                id: hostnameField

                width: parent.width
                readOnly: !page.creating
                //% "Hostname"
                label: qsTrId("sailfish_browser-me-login_edit_hostname")
                //% "example.com"
                placeholderText: qsTrId("sailfish_browser-ph-login_hostname")
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase | Qt.ImhUrlCharactersOnly

                EnterKey.onClicked: usernameField.focus = true
            }

            TextField {
                id: usernameField

                //% "Username"
                label: qsTrId("sailfish_browser-me-login_edit_username")
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase

                EnterKey.onClicked: passwordField.focus = true

                onTextChanged: errorHighlight = false
                //% "This login already exists for the host"
                description: errorHighlight ? qsTrId("sailfish_browser-me-login_edit_login_collision") : ""
            }

            PasswordField {
                id: passwordField

                EnterKey.onClicked: focus = false
                showEchoModeToggle: secureAction.available

                _automaticEchoModeToggle: false

                on_EchoModeToggleClicked: {
                    if (_usePasswordEchoMode) {
                        secureAction.perform(function () { _usePasswordEchoMode = false })
                    } else {
                        _usePasswordEchoMode = true
                    }
                }
            }

            Item {
                width: parent.width
                height: Theme.paddingSmall
            }
        }

        VerticalScrollDecorator {}
    }
}
